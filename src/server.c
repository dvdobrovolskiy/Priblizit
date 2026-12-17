#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "protocol.h"
#include "diagnostics.h"
#include "registration.h"
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <ctype.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
typedef SOCKET Socket;
#define BAD INVALID_SOCKET
#define poll WSAPoll
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
static int again(void) { return WSAGetLastError() == WSAEWOULDBLOCK; }
static void nonblock(Socket fd) {
  u_long one = 1;
  ioctlsocket(fd, FIONBIO, &one);
}
static void digest(const char *s, unsigned char *out) {
  BCRYPT_ALG_HANDLE alg;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, NULL, 0) ||
      BCryptHash(alg, NULL, 0, (PUCHAR)s, (ULONG)strlen(s), out, 20))
    abort();
  BCryptCloseAlgorithmProvider(alg, 0);
}
static void random_bytes(unsigned char *p, int n) {
  if (BCryptGenRandom(NULL, p, n, BCRYPT_USE_SYSTEM_PREFERRED_RNG))
    abort();
}
#else
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <strings.h>
#include <unistd.h>
#include <openssl/sha.h>
#include <openssl/rand.h>
typedef int Socket;
#define BAD (-1)
#define closesocket close
static int again(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
static void nonblock(Socket fd) { fcntl(fd, F_SETFL, O_NONBLOCK); }
static void digest(const char *s, unsigned char *out) {
  if (!SHA1((const unsigned char *)s, strlen(s), out))
    abort();
}
static void random_bytes(unsigned char *p, int n) {
  if (RAND_bytes(p, n) != 1)
    abort();
}
#endif
#include "web.h"

enum { ROOMS = 16, CLIENTS = 96, CAP = MAX_MEDIA + 32, QUEUE = 256 * 1024 };
typedef struct {
  char key[KEY_LEN + 1], title[49];
  time_t until;
  long owner, id;
  time_t idle_until;
  int instant;
} Room;
typedef struct {
  Socket fd;
  char source[48];
  int active, dead, closing, seat, inlen, outlen, offset, partial, frames;
  time_t last, second, last_report;
  unsigned dropped;
  unsigned char client_id[ID_BYTES];
  char token[KEY_LEN + 1];
  time_t bound, challenge_time;
  unsigned char endpoint[ADDRESS_BYTES], lan[ADDRESS_BYTES], candidate[ADDRESS_BYTES],
      challenge[CHALLENGE_BYTES];
  Room *room;
  unsigned char input[CAP], msg[CAP], out[QUEUE];
  char name[NAME_BYTES + 1];
  FILE *download;
} Peer;

static Room rooms[ROOMS];
static Peer *peers;
static char session[KEY_LEN + 1];
static char admin_csrf[KEY_LEN + 1];
static time_t expires;
static const char *password;
static int production;

static void issue(char *dst) {
  unsigned char id[KEY_LEN / 2];
  random_bytes(id, sizeof id);
  for (size_t i = 0; i < sizeof id; i++)
    sprintf(dst + i * 2, "%02x", id[i]);
}
static int equal(const char *a, const char *b) {
  size_t n = strlen(a);
  if (n != strlen(b))
    return 0;
  volatile unsigned diff = 0;
  for (size_t i = 0; i < n; i++)
    diff |= a[i] ^ b[i];
  return !diff;
}
static void queue(Peer *p, const void *data, int n) {
  if (n > QUEUE - p->outlen) {
    p->dead = 1;
    return;
  }
  if (p->offset + p->outlen + n > QUEUE) {
    memmove(p->out, p->out + p->offset, p->outlen);
    p->offset = 0;
  }
  memcpy(p->out + p->offset + p->outlen, data, n);
  p->outlen += n;
}
static void print(Peer *p, const char *fmt, ...) {
  char s[4096];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(s, sizeof s, fmt, ap);
  va_end(ap);
  if (n < 0 || n >= (int)sizeof s)
    p->dead = 1;
  else
    queue(p, s, n);
}
static void message(Peer *p, int type, int seat, const void *payload, int n) {
  /* Leave capacity for audio and control messages when a link falls behind. */
  if (type == 'V' && p->outlen > MAX_MEDIA) {
    p->dropped++;
    return;
  }
  unsigned char h[12] = {0x82};
  int len = n + 2, i = 2;
  if (len < 126)
    h[1] = (unsigned char)len;
  else if (len < 65536) {
    h[1] = 126;
    h[2] = len >> 8;
    h[3] = len;
    i = 4;
  } else {
    h[1] = 127;
    h[7] = 1;
    h[8] = len >> 8;
    h[9] = len;
    i = 10;
  }
  h[i++] = type;
  h[i++] = seat;
  queue(p, h, i);
  if (n)
    queue(p, payload, n);
}
static Socket rendezvous = BAD;

static void offer(Peer *to, Peer *other, const unsigned char *key) {
  unsigned char data[OFFER_BYTES] = {0};
  memcpy(data, other->endpoint, ADDRESS_BYTES);
  if (!memcmp(to->endpoint, other->endpoint, 4))
    memcpy(data + ADDRESS_BYTES, other->lan, ADDRESS_BYTES);
  memcpy(data + 2 * ADDRESS_BYTES, key, PAIR_KEY);
  message(to, 'P', other->seat, data, sizeof data);
}

/* Only a named WebSocket participant can register. Confirm return reachability
   before sharing a mapping. The server never forwards UDP payloads. */
static void binding(time_t now) {
  unsigned char data[BIND_BYTES + 1];
  struct sockaddr_in from = {0};
  socklen_t len = sizeof from;
  int n = recvfrom(rendezvous, (char *)data, sizeof data, 0, (struct sockaddr *)&from, &len);
  if (n != BIND_BYTES || memcmp(data, "PZ01", 4) || ntohs(from.sin_port) < 1024)
    return;
  unsigned char address[ADDRESS_BYTES];
  memcpy(address, &from.sin_addr, 4);
  memcpy(address + 4, &from.sin_port, 2);
  for (Peer *p = peers; p < peers + CLIENTS; p++) {
    if (!p->active || p->dead || !p->room || !p->name[0] || !p->token[0] ||
        memcmp(p->token, data + 4, KEY_LEN))
      continue;
    if (p->bound && !memcmp(address, p->endpoint, ADDRESS_BYTES))
      return;
    if (!p->challenge_time || memcmp(p->candidate, address, ADDRESS_BYTES) ||
        now - p->challenge_time > 5 ||
        memcmp(data + BIND_BYTES - CHALLENGE_BYTES, p->challenge, CHALLENGE_BYTES)) {
      if (p->challenge_time == now || (p->bound && now - p->bound < 5))
        return;
      p->challenge_time = now;
      memcpy(p->candidate, address, ADDRESS_BYTES);
      random_bytes(p->challenge, CHALLENGE_BYTES);
      memcpy(data, "PZ02", 4);
      memcpy(data + 4, p->challenge, CHALLENGE_BYTES);
      sendto(rendezvous, (char *)data, 4 + CHALLENGE_BYTES, 0, (struct sockaddr *)&from, len);
      return;
    }
    p->bound = now;
    p->challenge_time = 0;
    memcpy(p->endpoint, address, ADDRESS_BYTES);
    memcpy(p->lan, data + 4 + KEY_LEN, ADDRESS_BYTES);
    for (Peer *q = peers; q < peers + CLIENTS; q++) {
      if (q == p || !q->active || q->dead || !q->bound || q->room != p->room)
        continue;
      unsigned char key[PAIR_KEY];
      random_bytes(key, sizeof key);
      offer(p, q, key);
      offer(q, p, key);
    }
    return;
  }
}

static void broadcast(Peer *p, int type, const void *data, int n) {
  for (Peer *q = peers; q < peers + CLIENTS; q++)
    if (q != p && q->room == p->room && q->active && !q->dead && q->name[0])
      message(q, type, p->seat, data, n);
}
static void drop(Peer *p) {
  if (p->room && p->name[0] && p->room->until)
    broadcast(p, 'L', NULL, 0);
  if (p->room && p->room->instant) {
    int occupied = 0;
    for (Peer *q = peers; q < peers + CLIENTS; q++)
      if (q != p && q->room == p->room && !q->dead)
        occupied = 1;
    if (!occupied)
      p->room->idle_until = time(NULL) + 120;
  }
  closesocket(p->fd);
  if (p->download)
    fclose(p->download);
  p->active = 0;
  p->room = NULL;
}
static void end_room(Room *r) {
  for (Peer *p = peers; p < peers + CLIENTS; p++)
    if (p->room == r)
      p->dead = 1;
  memset(r, 0, sizeof *r);
}
static char log_path[4120];
static void append_report(const char *line) {
  FILE *out = fopen(log_path, "ab");
  if (!out)
    return;
  if (!fseek(out, 0, SEEK_END) && ftell(out) > 8 * 1024 * 1024 - LOG_LINE) {
    fclose(out);
    out = fopen(log_path, "wb");
    if (!out)
      return;
  }
  fputs(line, out);
  fclose(out);
}

#ifndef _WIN32
/* Linux relay. A nonblocking pipe keeps slow storage out of the media
   loop. Every line fits in one atomic pipe write, even under pressure. */
static int log_pipe[2] = {-1, -1};
static void *logger(void *unused) {
  (void)unused;
  FILE *in = fdopen(log_pipe[0], "r");
  char line[LOG_LINE];
  if (in) {
    while (fgets(line, sizeof line, in))
      append_report(line);
    fclose(in);
  }
  return NULL;
}
static void start_logger(void) {
  pthread_t thread;
  if (pipe(log_pipe) != 0)
    return;
  if (fcntl(log_pipe[1], F_SETFL, O_NONBLOCK) != 0 ||
      pthread_create(&thread, NULL, logger, NULL) != 0) {
    close(log_pipe[0]);
    close(log_pipe[1]);
    log_pipe[1] = -1;
    return;
  }
  pthread_detach(thread);
}
#endif

static void report(Peer *p, const unsigned char *data, int n) {
  time_t now = time(NULL);
  unsigned char legacy[REPORT_SIZE] = {0};
  if (n == 1 + ID_BYTES + 4 * DIRECT_TX) {
    memcpy(legacy, data, n);
    data = legacy;
    n = REPORT_SIZE;
  }
  if (n != REPORT_SIZE || data[0] != 1 || now - p->last_report < 4)
    return;
  if (p->last_report && memcmp(p->client_id, data + 1, ID_BYTES))
    return;
  memcpy(p->client_id, data + 1, ID_BYTES);
  p->last_report = now;
  char line[LOG_LINE];
  format_report(line, p->room->id, p->seat, data, p->dropped);
  p->dropped = 0;
#ifdef _WIN32
  append_report(line);
#else
  if (log_pipe[1] >= 0 && write(log_pipe[1], line, strlen(line)) < 0)
    return;
#endif
}

static void dispatch(Peer *p, unsigned char *m, int n) {
  if (n < 1) {
    p->dead = 1;
    return;
  }
  int type = *m++;
  n--;
  if (type == 'N' && !p->name[0] && n > 0 && n <= NAME_BYTES) {
    for (int i = 0; i < n; i++)
      if (m[i] < 32) {
        p->dead = 1;
        return;
      }
    memcpy(p->name, m, n);
    p->name[n] = 0;
    char label[96];
    if (p->room->instant)
      snprintf(label, sizeof label, "Room #%ld", p->room->id);
    else
      snprintf(label, sizeof label, "#%ld  %s", p->room->id, p->room->title);
    message(p, 'W', p->seat, label, (int)strlen(label));
    for (Peer *q = peers; q < peers + CLIENTS; q++)
      if (q != p && q->room == p->room && !q->dead && q->name[0])
        message(p, 'N', q->seat, q->name, (int)strlen(q->name));
  } else if (!p->name[0]) {
    p->dead = 1;
    return;
  } else if (type == 'S' && !n && p->token[0]) {
    for (Peer *q = peers; q < peers + CLIENTS; q++)
      if (q != p && q->room == p->room && q->active && !q->dead && q->name[0] && q->token[0])
        message(q, 'S', p->seat, NULL, 0);
    return;
  } else if (type == 'v' || type == 'a') {
    if (!p->token[0] || n < 1 || (type == 'v' && (n <= 5 || m[1] != 255 || m[2] != 216)) ||
        (type == 'a' && n != PCM_BYTES + 1)) {
      p->dead = 1;
      return;
    }
    for (Peer *q = peers; q < peers + CLIENTS; q++)
      if (q != p && q->room == p->room && q->active && !q->dead && q->name[0] &&
          (m[0] & (1 << q->seat)))
        message(q, type == 'v' ? 'V' : 'A', p->seat, m + 1, n - 1);
    return;
  } else if (type == 'D') {
    report(p, m, n);
    return;
  } else if (type == 'H' && !n) {
    message(p, 'H', p->seat, NULL, 0);
    return;
  } else if (!((type == 'V' && n <= MAX_MEDIA && n > 4 && m[0] == 255 && m[1] == 216) ||
               (type == 'A' && n == PCM_BYTES) || (type == 'C' && !n))) {
    p->dead = 1;
    return;
  }
  broadcast(p, type, m, n);
}
/* Masked RFC 6455 client frames, including fragmented binary messages. */
static void frames(Peer *p) {
  unsigned char *b = p->input;
  while (!p->dead && p->inlen >= 2) {
    int op = b[0] & 15, fin = b[0] & 128, i = 2;
    uint64_t size = b[1] & 127;
    if ((b[0] & 112) || !(b[1] & 128)) {
      p->dead = 1;
      return;
    }
    if (size >= 126) {
      int bytes = size == 126 ? 2 : 8;
      if (p->inlen < 2 + bytes)
        return;
      size = 0;
      while (bytes--)
        size = (size << 8) | b[i++];
    }
    if (size > MAX_MEDIA + 2u - p->partial || (op >= 8 && (!fin || size > 125))) {
      p->dead = 1;
      return;
    }
    int n = (int)size, total = i + 4 + n;
    if (p->inlen < total)
      return;
    if (++p->frames > 150) {
      p->dead = 1;
      return;
    }
    unsigned char *payload = b + i + 4;
    for (int j = 0; j < n; j++)
      payload[j] ^= b[i + (j & 3)];
    if (op == 9) {
      unsigned char pong[] = {138, (unsigned char)n};
      queue(p, pong, 2);
      queue(p, payload, n);
    } else if (op == 10) {
    } else if ((op == 2 && !p->partial) || (op == 0 && p->partial)) {
      memcpy(p->msg + p->partial, payload, n);
      p->partial += n;
      if (fin) {
        dispatch(p, p->msg, p->partial);
        p->partial = 0;
      }
    } else {
      p->dead = 1;
      return;
    }
    p->inlen -= total;
    memmove(b, b + total, p->inlen);
  }
}

static void reply(Peer *p, const char *status, const char *extra) {
  print(p,
        "HTTP/1.1 %s\r\nConnection: close\r\nCache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"
        "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; frame-ancestors "
        "'none'; form-action 'self'; base-uri 'none'\r\n%s\r\n",
        status, extra);
  p->closing = 1;
}
static void render_page(Peer *p, int admin) {
  reply(p, "200 OK",
        admin ? "Content-Type: text/html; charset=utf-8\r\n"
                "X-Robots-Tag: noindex, nofollow\r\n"
              : "Content-Type: text/html; charset=utf-8\r\n");
  queue(p, head, sizeof head - 1);
}
static void redirect(Peer *p, int member) {
  reply(p, "303 See Other", member ? "Location: /rooms\r\n" : "Location: /superadmin\r\n");
}
static void escape_name(char *out, const char *name) {
  for (; *name; name++) {
    const char *html = NULL;
    if (*name == '<')
      html = "&lt;";
    if (*name == '>')
      html = "&gt;";
    if (*name == '&')
      html = "&amp;";
    if (html) {
      strcpy(out, html);
      out += strlen(html);
    } else
      *out++ = *name;
  }
  *out = 0;
}
static void signup_page(Peer *p, const char *error) {
  if (error)
    reply(p, "400 Bad Request", "Content-Type: text/html; charset=utf-8\r\n");
  else
    reply(p, "200 OK", "Content-Type: text/html; charset=utf-8\r\n");
  queue(p, head, sizeof head - 1);
  print(p,
        "<main class='panel signup'><small>HOST REGISTRATION</small>"
        "<h1>Choose your name</h1><p>Enter a display name to start hosting. No password, email or "
        "confirmation required.</p>"
        "<form method=post action=/register><label for=name>Display name</label>"
        "<input id=name name=name autocomplete=nickname placeholder='Your name' required "
        "maxlength=32 autofocus>"
        "%s<button>Continue &rarr;</button></form>"
        "<small>This browser remembers you for 30 days. The superadmin can see your name and "
        "registration date.</small>"
        "<footer>Already have a room key? <a href=/PriblizitSetup.exe>Download the "
        "app</a></footer></main>",
        error ? "<p role=alert>Use a visible name up to 64 UTF-8 bytes long.</p>" : "");
}
static void list_registrations(Peer *p, long before) {
  render_page(p, 1);
  long total = registration_count();
  long first = before > 0 && before <= total ? before - 1 : total;
  long bottom = first > 25 ? first - 24 : 1;
  print(p,
        "<main class=panel><a href=/superadmin>&larr; Meeting rooms</a>"
        "<h1>Registrations <em>%ld</em></h1><p>Names are unverified. Each registration has its own "
        "number.</p>",
        total);
  if (!total)
    print(p, "<article>No registrations yet.</article>");
  for (long id = first; id >= bottom; id--) {
    Registration row;
    char name[NAME_BYTES * 5 + 1], date[48] = "";
    if (!registration_read(id, &row)) {
      print(p, "<p>Unable to read registration.</p>");
      break;
    }
    escape_name(name, row.name);
    time_t created = (time_t)atoll(row.created);
    struct tm *utc = gmtime(&created);
    if (utc)
      strftime(date, sizeof date, "%Y-%m-%d %H:%M UTC", utc);
    print(p, "<article><strong><bdi>%s</bdi></strong><span>#%ld &middot; %s</span></article>", name,
          id, date);
  }
  print(p, "<footer><a href=/superadmin/registrations>Newest first</a>");
  if (bottom > 1)
    print(p, "<a href='/superadmin/registrations?before=%ld'>Older registrations &rarr;</a>",
          bottom);
  print(p, "</footer></main>");
}
/* Serve a bounded tail as plain text, never interpret it as HTML. */
static void diagnostics(Peer *p) {
  reply(p, "200 OK", "Content-Type: text/plain; charset=utf-8\r\nX-Robots-Tag: noindex\r\n");
  FILE *in = fopen(log_path, "rb");
  if (!in) {
    print(p, "No video diagnostics yet.\n");
    return;
  }
  char line[LOG_LINE];
  if (!fseek(in, 0, SEEK_END) && ftell(in) > 128 * 1024) {
    if (!fseek(in, -128 * 1024, SEEK_END))
      fgets(line, sizeof line, in);
  } else
    rewind(in);
  while (fgets(line, sizeof line, in) && !p->dead)
    queue(p, line, (int)strlen(line));
  fclose(in);
}

static void admin_login(Peer *p, int for_diagnostics) {
  render_page(p, 1);
  print(p, "<main class=panel><h1>Superadmin</h1>");
  if (for_diagnostics)
    print(p, "<p>Sign in to view video diagnostics.</p>");
  print(p, "<form class=row method=post action=/superadmin/login>");
  if (for_diagnostics)
    print(p, "<input type=hidden name=next value=diagnostics>");
  print(p, "<input name=password type=password placeholder='Admin password' aria-label='Admin "
           "password' autocomplete=current-password required>"
           "<button>Sign in</button></form><footer><a href=/register>Register as a host "
           "&rarr;</a></footer></main>");
}

static void dashboard(Peer *p, const Member *member) {
  render_page(p, member == NULL);
  const char *prefix = member ? "/rooms" : "/superadmin",
             *csrf = member ? member->csrf : admin_csrf;
  print(p, "<main class=panel>");
  if (member) {
    char name[NAME_BYTES * 5 + 1];
    escape_name(name, member->record.name);
    print(p, "<small>Signed in as <bdi>%s</bdi></small><h1>My rooms</h1>", name);
  } else
    print(p,
          "<div class=row><strong>Superadmin</strong><a class=navlink "
          "href=/superadmin/registrations>Registrations (%ld) &rarr;</a>"
          "<a class=navlink href=/superadmin/diagnostics>Video diagnostics &rarr;</a></div>"
          "<h1>Meeting rooms</h1>",
          registration_count());
  print(p,
        "<form class=row method=post action=%s/create>"
        "<input type=hidden name=csrf value=%s><input name=title placeholder='Room name' "
        "aria-label='Room name' maxlength=48 required>"
        "<button>Create room</button></form><small>Share the key only with your guests. Rooms "
        "expire after 8 hours or a server restart. Replacing a key disconnects everyone.</small>",
        prefix, csrf);
  int count = 0;
  for (int i = 0; i < ROOMS; i++) {
    Room *r = rooms + i;
    if (!r->until || (member && r->owner != member->id))
      continue;
    count++;
    int used = 0;
    for (int j = 0; j < CLIENTS; j++)
      if (peers[j].room == r && !peers[j].dead)
        used++;
    print(p, "<article><div><strong>%s</strong>", r->title);
    print(p, "<small>Room #%ld%s</small>", r->id, r->instant ? " &middot; Created in app" : "");
    if (!member && r->owner) {
      Registration owner;
      if (registration_read(r->owner, &owner)) {
        char name[NAME_BYTES * 5 + 1];
        escape_name(name, owner.name);
        print(p, "<small>Host #%ld &middot; <bdi>%s</bdi></small>", r->owner, name);
      }
    }
    print(p,
          "<small>%d / 4 connected &middot; %ld min left</small><code>%s</code></div>"
          "<form method=post action=%s/manage class=row><input type=hidden name=csrf value=%s>"
          "<input type=hidden name=key value=%s><button class=plain name=act value=rotate>Replace "
          "key</button>"
          "<button class=end name=act value=end>End room</button></form></article>",
          used, (long)((r->until - time(NULL) + 59) / 60), r->key, prefix, csrf, r->key);
  }
  if (!count)
    print(p, "<article>No active rooms. Create one to get a session key.</article>");
  if (member)
    print(p, "<p>Open <a href=/PriblizitSetup.exe>Priblizit for Windows</a> and paste your session "
             "key to join. Your camera and microphone start off.</p>"
             "<small>Signing out or clearing cookies removes your access to these rooms. A name "
             "alone cannot restore access.</small>");
  print(p,
        "<footer><a href=%s>Refresh rooms</a><form method=post action=%s/logout><input type=hidden "
        "name=csrf value=%s><button class=plain>Sign out</button></form></footer></main>",
        member ? "/rooms" : "/superadmin", prefix, csrf);
}
/* Return a bounded, decoded application/x-www-form-urlencoded field. */
static int field(const char *body, const char *key, char *dst, int cap) {
  int len = (int)strlen(key);
  *dst = 0;
  while (body && *body) {
    if (!strncmp(body, key, len) && body[len] == '=') {
      body += len + 1;
      int n = 0;
      while (*body && *body != '&') {
        unsigned char c = *body++;
        if (c == '+')
          c = ' ';
        else if (c == '%') {
          if (!isxdigit((unsigned char)body[0]) || !isxdigit((unsigned char)body[1]))
            return 0;
          char hex[] = {body[0], body[1], 0};
          c = (unsigned char)strtol(hex, NULL, 16);
          body += 2;
        }
        if (!c || n >= cap - 1)
          return 0;
        dst[n++] = (char)c;
      }
      dst[n] = 0;
      return n > 0;
    }
    body = strchr(body, '&');
    if (body)
      body++;
  }
  return 0;
}
static void registration_post(Peer *p, const char *body, Member *user, const char *source) {
  char extra[256];
  int seconds = throttle_registration(source, time(NULL));
  if (seconds) {
    snprintf(extra, sizeof extra, "Content-Type: text/html; charset=utf-8\r\nRetry-After: %d\r\n",
             seconds);
    reply(p, "429 Too Many Requests", extra);
    queue(p, head, sizeof head - 1);
    print(p,
          "<main class=panel><h1>Please wait</h1><p>Too many registration attempts. Try again in "
          "%d seconds.</p><a href=/register>Back to registration</a></main>",
          seconds);
    return;
  }
  char name[256];
  if (!field(body, "name", name, sizeof name) || !clean_name(name)) {
    signup_page(p, "invalid");
    return;
  }
  char secret[KEY_LEN + 1];
  memset(user, 0, sizeof *user);
  strcpy(user->record.name, name);
  issue(secret);
  if (!register_member(user, secret)) {
    reply(p, "503 Service Unavailable", "");
    print(p, "Unable to save registration. Please try again later.");
    return;
  }
  snprintf(extra, sizeof extra,
           "Location: /rooms\r\nSet-Cookie: pz_host=%ld.%s; Path=/; HttpOnly; SameSite=Lax; "
           "Max-Age=2592000%s\r\n",
           user->id, secret, production ? "; Secure" : "");
  reply(p, "303 See Other", extra);
}
static void fresh_key(Room *room) {
  char key[KEY_LEN + 1];
  for (;;) {
    issue(key);
    int i = 0;
    while (i < ROOMS && (!rooms[i].until || strcmp(key, rooms[i].key)))
      i++;
    if (i == ROOMS)
      break;
  }
  strcpy(room->key, key);
}

/* Both the dashboard and the desktop use the same persistent ID sequence.
   The numeric label alone never authorizes joining or managing a room. */
static Room *create_room(Peer *p, const char *title, long owner) {
  int empty = -1, free_slots = 0;
  for (int i = 0; i < ROOMS; i++) {
    if (!rooms[i].until) {
      free_slots++;
      empty = i;
    }
  }
  if (empty < 0 || (!title && free_slots <= 2)) {
    reply(p, "409 Conflict", "");
    print(p, "All rooms are in use.");
    return NULL;
  }
  long id = allocate_room_id();
  if (!id) {
    reply(p, "503 Service Unavailable", "");
    return NULL;
  }
  Room *r = &rooms[empty];
  r->id = id;
  r->instant = !title;
  r->owner = owner;
  strcpy(r->title, title ? title : "Instant meeting");
  fresh_key(r);
  r->until = time(NULL) + 8 * 3600;
  if (r->instant)
    r->idle_until = time(NULL) + 120;
  return r;
}

static void instant_room(Peer *p, const char *source) {
  int retry = throttle_rooms(source, time(NULL));
  char extra[192];
  if (retry) {
    snprintf(extra, sizeof extra, "Retry-After: %d\r\n", retry);
    reply(p, "429 Too Many Requests", extra);
    return;
  }
  Room *r = create_room(p, NULL, 0);
  if (!r)
    return;
  snprintf(extra, sizeof extra,
           "X-Priblizit-Room: %ld\r\nContent-Type: text/plain\r\nContent-Length: %d\r\n", r->id,
           KEY_LEN);
  reply(p, "201 Created", extra);
  queue(p, r->key, KEY_LEN);
}

static void post(Peer *p, char *path, const char *body, int auth, Member *user,
                 const char *source) {
  char val[512];
  if (!strcmp(path, "/register")) {
    if (user->id)
      redirect(p, 1);
    else
      registration_post(p, body, user, source);
    return;
  }
  if (!strcmp(path, "/superadmin/login")) {
    static time_t window;
    static int failures;
    if (time(NULL) - window >= 30) {
      window = time(NULL);
      failures = 0;
    }
    if (failures >= 20) {
      reply(p, "429 Too Many Requests", "Retry-After: 30\r\n");
      print(p, "Try again in 30 seconds.");
      return;
    }
    if (!field(body, "password", val, sizeof val) || !equal(val, password)) {
      failures++;
      reply(p, "403 Forbidden", "");
      print(p, "Incorrect password. Go back and try again.");
      return;
    }
    failures = 0;
    issue(session);
    issue(admin_csrf);
    expires = time(NULL) + 8 * 3600;
    const char *destination = field(body, "next", val, sizeof val) && !strcmp(val, "diagnostics")
                                  ? "/superadmin/diagnostics"
                                  : "/superadmin";
    char extra[256];
    snprintf(extra, sizeof extra,
             "Location: %s\r\nSet-Cookie: pz_admin=%s; Path=/superadmin; HttpOnly; "
             "SameSite=Strict; "
             "Max-Age=28800%s\r\n",
             destination, session, production ? "; Secure" : "");
    reply(p, "303 See Other", extra);
    return;
  }
  /* Separate routes so a superadmin can use a host profile in the same browser
     without giving a member action the superadmin's authority. */
  int member = !strncmp(path, "/rooms/", 7);
  if (member)
    path += strlen("/rooms");
  else if (!strncmp(path, "/superadmin/", sizeof("/superadmin")))
    path += strlen("/superadmin");
  else {
    reply(p, "404 Not Found", "");
    return;
  }
  const char *csrf = member ? user->csrf : admin_csrf;
  if (!(member ? user->id > 0 : auth) || !field(body, "csrf", val, sizeof val) ||
      !equal(val, csrf)) {
    reply(p, "403 Forbidden", "");
    return;
  }
  if (!strcmp(path, "/logout")) {
    if (member) {
      if (!sign_out_member(user->id)) {
        reply(p, "503 Service Unavailable", "");
        return;
      }
      reply(p, "303 See Other",
            "Location: /register\r\nSet-Cookie: pz_host=; Path=/; HttpOnly; Max-Age=0\r\n");
    } else {
      expires = 0;
      session[0] = 0;
      reply(p, "303 See Other",
            "Location: /superadmin\r\nSet-Cookie: pz_admin=; Path=/superadmin; Max-Age=0\r\n");
    }
    return;
  }
  if (!strcmp(path, "/create") && field(body, "title", val, 49)) {
    if (strpbrk(val, "<>&\"'") || strspn(val, " ") == strlen(val))
      goto invalid;
    for (char *s = val; *s; s++)
      if ((unsigned char)*s < 32)
        goto invalid;
    if (create_room(p, val, member ? user->id : 0))
      redirect(p, member);
    return;
  }
  if (!strcmp(path, "/manage") && field(body, "key", val, sizeof val)) {
    for (int i = 0; i < ROOMS; i++)
      if (rooms[i].until && (!member || rooms[i].owner == user->id) && equal(val, rooms[i].key)) {
        if (!field(body, "act", val, sizeof val))
          goto invalid;
        if (!strcmp(val, "rotate")) {
          Room copy = rooms[i];
          end_room(rooms + i);
          rooms[i] = copy;
          fresh_key(rooms + i);
          if (rooms[i].instant)
            rooms[i].idle_until = time(NULL) + 120;
        } else if (!strcmp(val, "end"))
          end_room(rooms + i);
        else
          goto invalid;
        redirect(p, member);
        return;
      }
  }
invalid:
  reply(p, "400 Bad Request", "");
  print(
      p,
      "Invalid request. Use a short room name without HTML punctuation, or refresh the dashboard.");
}
static void upgrade(Peer *p, const char *key, const char *token, int direct) {
  if (!key || strlen(key) != 24 || !token || strncmp(token, "Bearer ", 7)) {
    reply(p, "401 Unauthorized", "");
    return;
  }
  Room *r = NULL;
  for (int i = 0; i < ROOMS; i++)
    if (rooms[i].until > time(NULL) && equal(token + 7, rooms[i].key))
      r = rooms + i;
  if (!r) {
    reply(p, "403 Forbidden", "");
    return;
  }
  int taken = 0;
  for (int i = 0; i < CLIENTS; i++)
    if (peers[i].room == r && !peers[i].dead)
      taken |= 1 << peers[i].seat;
  int id = 0;
  while (taken & (1 << id))
    id++;
  if (id >= SEATS) {
    reply(p, "409 Conflict", "");
    return;
  }
  char challenge[80], accept[29];
  unsigned char hash[21] = {0};
  snprintf(challenge, sizeof challenge, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
  digest(challenge, hash);
  const char *abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (int j = 0; j < 7; j++) {
    unsigned v = (hash[3 * j] << 16) | (hash[3 * j + 1] << 8) | hash[3 * j + 2];
    for (int k = 0; k < 4; k++)
      accept[4 * j + k] = abc[(v >> (18 - 6 * k)) & 63];
  }
  accept[27] = '=';
  accept[28] = 0;
  char extra[80] = {0};
  if (direct && rendezvous != BAD) {
    issue(p->token);
    snprintf(extra, sizeof extra, "X-Priblizit-P2P: %s\r\n", p->token);
  }
  print(p,
        "HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: "
        "websocket\r\nSec-WebSocket-Accept: %s\r\nX-Priblizit-Stats-V1: %ld\r\n%s\r\n",
        accept, r->id, extra);
  p->seat = id;
  p->room = r;
  r->idle_until = 0;
}
/* Caddy appends the verified peer at the right edge. Never key the
   limiter on a client-supplied prefix or trust these headers in local mode. */
static void forwarded_source(char *dest, const char *value) {
  const char *last = strrchr(value, ',');
  const char *address = last ? last + 1 : value;
  while (*address == ' ' || *address == '\t')
    address++;
  unsigned char bytes[16];
  if (inet_pton(AF_INET, address, bytes) == 1)
    inet_ntop(AF_INET, bytes, dest, 48);
  else if (inet_pton(AF_INET6, address, bytes) == 1) {
    /* Count rotating IPv6 privacy addresses in the same /64 together. */
    memset(bytes + 8, 0, 8);
    inet_ntop(AF_INET6, bytes, dest, 48);
  }
}
static void http(Peer *p) {
  char *req = (char *)p->input;
  req[p->inlen] = 0;
  char *end = strstr(req, "\r\n\r\n");
  if (!end) {
    if (p->inlen > 8192)
      p->dead = 1;
    return;
  }
  int hlen = (int)(end - req) + 4;
  if (hlen > 8192) {
    p->dead = 1;
    return;
  }
  char headers[8193];
  memcpy(headers, req, hlen);
  headers[hlen] = 0;
  char method[8], path[128], *line = strtok(headers, "\r\n");
  if (!line || sscanf(line, "%7s %127s", method, path) != 2) {
    p->dead = 1;
    return;
  }
  char *key = NULL, *token = NULL;
  int auth = 0, length = 0, ws = 0, cross_site = 0, create = 0, direct = 0;
  char host_cookie[64] = {0}, source[48];
  strcpy(source, p->source);
  while ((line = strtok(NULL, "\r\n"))) {
    char *v = strchr(line, ':');
    if (!v)
      continue;
    *v++ = 0;
    while (*v == ' ')
      v++;
    if (!strcasecmp(line, "Content-Length")) {
      if (strlen(v) > 5 || strspn(v, "0123456789") != strlen(v) || (length = atoi(v)) > 2048) {
        p->dead = 1;
        return;
      }
    }
    if (!strcasecmp(line, "Transfer-Encoding")) {
      p->dead = 1;
      return;
    }
    if (!strcasecmp(line, "X-Priblizit-P2P") && !strcmp(v, "1"))
      direct = 1;
    if (!strcasecmp(line, "X-Priblizit-Create") && !strcmp(v, "1"))
      create = 1;
    if (!strcasecmp(line, "Sec-WebSocket-Key"))
      key = v;
    if (!strcasecmp(line, "Upgrade") && !strcasecmp(v, "websocket"))
      ws = 1;
    if (!strcasecmp(line, "Authorization"))
      token = v;
    if (production && !strcasecmp(line, "X-Forwarded-For"))
      forwarded_source(source, v);
    if (!strcasecmp(line, "Sec-Fetch-Site") && !strcasecmp(v, "cross-site"))
      cross_site = 1;
    if (!strcasecmp(line, "Cookie")) {
      for (char *q = v; q && *q;) {
        while (*q == ' ')
          q++;
        if (!strncmp(q, "pz_host=", 8)) {
          size_t n = strcspn(q + 8, ";");
          if (n < sizeof host_cookie) {
            memcpy(host_cookie, q + 8, n);
            host_cookie[n] = 0;
          }
        }
        if (expires > time(NULL) && !strncmp(q, "pz_admin=", 9) && strcspn(q + 9, ";") == KEY_LEN &&
            !memcmp(q + 9, session, KEY_LEN))
          auth = 1;
        q = strchr(q, ';');
        if (q)
          q++;
      }
    }
  }
  if (p->inlen < hlen + length)
    return;
  req[hlen + length] = 0;
  Member user = {0};
  if (host_cookie[0])
    identify_member(&user, host_cookie);
  if (!strcmp(method, "POST")) {
    if (cross_site)
      reply(p, "403 Forbidden", "");
    else if (!strcmp(path, "/api/rooms")) {
      if (!create || length)
        reply(p, "400 Bad Request", "");
      else
        instant_room(p, source);
    } else
      post(p, path, req + hlen, auth, &user, source);
  } else if (strcmp(method, "GET"))
    reply(p, "405 Method Not Allowed", "");
  else if (!strcmp(path, "/") || !strncmp(path, "/?", 2)) {
    render_page(p, 0);
    queue(p, landing, sizeof landing - 1);
  } else if (!strcmp(path, "/admin") || !strcmp(path, "/admin/")) {
    /* The 0.2 desktop client's Room admin button used this address. */
    reply(p, "302 Found", "Location: /register\r\n");
  } else if (!strcmp(path, "/register")) {
    if (user.id)
      redirect(p, 1);
    else
      signup_page(p, NULL);
  } else if (!strcmp(path, "/rooms")) {
    if (!user.id)
      reply(p, "303 See Other", "Location: /register\r\n");
    else
      dashboard(p, &user);
  } else if (!strcmp(path, "/superadmin") || !strcmp(path, "/superadmin/")) {
    if (auth)
      dashboard(p, NULL);
    else
      admin_login(p, 0);
  } else if (!strcmp(path, "/superadmin/diagnostics") ||
             !strcmp(path, "/superadmin/diagnostics/")) {
    if (auth)
      diagnostics(p);
    else
      admin_login(p, 1);
  } else if (!strcmp(path, "/superadmin/registrations") ||
             !strncmp(path, "/superadmin/registrations?before=",
                      strlen("/superadmin/registrations?before="))) {
    if (!auth)
      reply(p, "403 Forbidden", "");
    else
      list_registrations(p, strchr(path, '=') ? strtol(strchr(path, '=') + 1, NULL, 10) : 0);
  } else if (!strcmp(path, "/health")) {
    reply(p, "200 OK", "");
    print(p, "ok");
  } else if ((!strcmp(path, "/PriblizitSetup.exe") || !strcmp(path, "/Priblizit.exe")) &&
             (p->download = fopen(path + 1, "rb"))) {
    fseek(p->download, 0, SEEK_END);
    long size = ftell(p->download);
    rewind(p->download);
    char extra[256];
    snprintf(extra, sizeof extra,
             "Content-Type: application/octet-stream\r\nContent-Disposition: attachment; "
             "filename=%s\r\nContent-Length: %ld\r\n",
             path + 1, size);
    reply(p, "200 OK", extra);
  } else if (!strcmp(path, "/call") && ws && p->inlen == hlen)
    upgrade(p, key, token, direct);
  else
    reply(p, "404 Not Found", "");
  p->inlen = 0;
}
static void io(Peer *p, int events, time_t now) {
  if (events & (POLLERR | POLLNVAL | POLLHUP)) {
    p->dead = 1;
    return;
  }
  if (events & POLLIN) {
    int n = recv(p->fd, (char *)p->input + p->inlen, CAP - 1 - p->inlen, 0);
    if (n <= 0) {
      if (!n || !again())
        p->dead = 1;
      return;
    }
    if (p->second != now) {
      p->second = now;
      p->frames = 0;
    }
    p->inlen += n;
    if (p->room) {
      if (p->name[0])
        p->last = now;
      frames(p);
    } else
      http(p);
  }
  if (events & POLLOUT) {
    int n = send(p->fd, (char *)p->out + p->offset, p->outlen, 0);
    if (n <= 0) {
      if (!n || !again())
        p->dead = 1;
      return;
    }
    p->outlen -= n;
    p->offset += n;
    if (!p->outlen) {
      p->offset = 0;
      if (p->download)
        p->outlen = (int)fread(p->out, 1, QUEUE, p->download);
      if (p->closing && !p->outlen)
        p->dead = 1;
    }
  }
}
#ifndef _WIN32
/* One-time handoff for a running relay. The operator supplies
   expiration, key, title, optional owner and existing ID separated by tabs in the private
   data volume. Never persist these keys as part of the registration list. */
static int import_legacy_rooms(void) {
  const char *path = "/data/rooms.once";
  FILE *f = fopen(path, "rb");
  if (!f)
    return errno == ENOENT;
  char line[160];
  int count = 0;
  while (fgets(line, sizeof line, f)) {
    char *end = NULL;
    long long expiry = strtoll(line, &end, 10);
    if (count >= ROOMS || end == line || *end != '\t')
      goto bad;
    char *key = end + 1;
    if (strspn(key, "0123456789abcdef") != KEY_LEN || key[KEY_LEN] != '\t')
      goto bad;
    key[KEY_LEN] = 0;
    char *title = key + KEY_LEN + 1;
    title[strcspn(title, "\r\n")] = 0;
    long owner = 0, existing = 0;
    char *owner_id = strchr(title, '\t');
    if (owner_id) {
      *owner_id++ = 0;
      owner = strtol(owner_id, &end, 10);
      if (end == owner_id || owner < 0 || owner > registration_count())
        goto bad;
      if (*end == '\t') {
        existing = strtol(end + 1, &end, 10);
        if (!issued_room_id(existing))
          goto bad;
      }
      if (*end)
        goto bad;
    }
    if (!*title || strlen(title) >= sizeof rooms[0].title || strpbrk(title, "<>&\"'\t") ||
        expiry > time(NULL) + 8 * 3600)
      goto bad;
    if (expiry <= time(NULL))
      continue;
    for (int i = 0; i < count; i++)
      if (existing == rooms[i].id || !strcmp(key, rooms[i].key))
        goto bad;
    Room *r = &rooms[count++];
    strcpy(r->key, key);
    strcpy(r->title, title);
    r->owner = owner;
    r->id = existing ? existing : allocate_room_id();
    if (!r->id)
      goto bad;
    r->until = (time_t)expiry;
  }
  if (ferror(f))
    goto bad;
  fclose(f);
  return remove(path) == 0;
bad:
  fclose(f);
  return 0;
}
#endif
int server(int port, int external) {
  password = getenv("PRIBLIZIT_ADMIN");
  production = external;
  if (!password || strlen(password) < 16 || strlen(password) > 128 || port < 1 || port > 65535) {
    fprintf(stderr, "Set PRIBLIZIT_ADMIN (16-128 characters) and a valid port.\n");
    return 2;
  }
#ifdef _WIN32
  WSADATA w;
  if (WSAStartup(MAKEWORD(2, 2), &w))
    return 2;
#else
  signal(SIGPIPE, SIG_IGN);
#endif
  Socket listener = socket(AF_INET, SOCK_STREAM, 0);
  if (listener == BAD)
    return 2;
  struct sockaddr_in addr = {0};
  addr.sin_family = AF_INET;
  addr.sin_port = htons((unsigned short)port);
  addr.sin_addr.s_addr = htonl(external ? INADDR_ANY : INADDR_LOOPBACK);
#ifndef _WIN32
  int one = 1;
  setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
  if (bind(listener, (struct sockaddr *)&addr, sizeof addr) || listen(listener, 64)) {
    perror("listen");
    return 2;
  }
  if (!registrations_open()) {
    fprintf(stderr, "Cannot open registration database.\n");
    return 2;
  }
  const char *db_path = getenv("PRIBLIZIT_REGISTRATIONS");
  snprintf(log_path, sizeof log_path, "%s.video.log",
           db_path && *db_path ? db_path : "registrations.dat");
#ifndef _WIN32
  start_logger();
#endif
  nonblock(listener);
  rendezvous = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (rendezvous != BAD) {
    addr.sin_port = htons(external ? DIRECT_PORT : port);
    if (bind(rendezvous, (struct sockaddr *)&addr, sizeof addr)) {
      closesocket(rendezvous);
      rendezvous = BAD;
    } else
      nonblock(rendezvous);
  }
  /* The desktop process also contains this server. Reserve its queues only
     when running in server mode. */
  peers = calloc(CLIENTS, sizeof *peers);
  if (!peers)
    return 2;
#ifndef _WIN32
  if (external && !import_legacy_rooms()) {
    fprintf(stderr, "Unable to import legacy rooms.\n");
    return 2;
  }
#endif
  for (;;) {
    struct pollfd fds[CLIENTS + 2] = {{listener, POLLIN, 0}};
    Peer *map[CLIENTS + 1];
    int count = 1;
    time_t now = time(NULL);
    for (int i = 0; i < ROOMS; i++)
      if (rooms[i].until &&
          (rooms[i].until <= now || (rooms[i].idle_until && rooms[i].idle_until <= now)))
        end_room(rooms + i);
    for (Peer *p = peers; p < peers + CLIENTS; p++)
      if (p->active) {
        if (p->dead || now - p->last > (p->room && p->name[0] ? 24 : p->closing ? 60 : 8)) {
          drop(p);
          continue;
        }
        fds[count].fd = p->fd;
        fds[count].events = (p->closing ? 0 : POLLIN) | (p->outlen ? POLLOUT : 0);
        map[count++] = p;
      }
    if (rendezvous != BAD)
      fds[count] = (struct pollfd){rendezvous, POLLIN, 0};
    int ready = poll(fds, count + (rendezvous != BAD), 1000);
    if (ready < 0) {
      if (again())
        continue;
      return 3;
    }
    now = time(NULL);
    for (int i = 1; i < count; i++)
      if (fds[i].revents && !map[i]->dead)
        io(map[i], fds[i].revents, now);
    if (rendezvous != BAD && (fds[count].revents & POLLIN))
      binding(now);
    if (fds[0].revents & POLLIN) {
      struct sockaddr_in remote = {0};
      socklen_t remote_len = sizeof remote;
      Socket fd = accept(listener, (struct sockaddr *)&remote, &remote_len);
      if (fd == BAD)
        continue;
      Peer *p = peers;
      while (p < peers + CLIENTS && p->active)
        p++;
      if (p == peers + CLIENTS) {
        closesocket(fd);
        continue;
      }
      int low_latency = 1;
      setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&low_latency, sizeof low_latency);
      nonblock(fd);
      memset(p, 0, offsetof(Peer, input));
      p->name[0] = 0;
      p->download = NULL;
      inet_ntop(AF_INET, &remote.sin_addr, p->source, sizeof p->source);
      p->fd = fd;
      p->active = 1;
      p->last = now;
    }
  }
}
#ifndef _WIN32
int main(int argc, char **argv) {
  return server(argc > 1 ? atoi(argv[1]) : 8080, argc > 2 && !strcmp(argv[2], "--proxy"));
}
#endif
