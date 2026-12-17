#include "protocol.h"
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
} Room;
typedef struct {
  Socket fd;
  int active, dead, closing, seat, inlen, outlen, offset, partial, frames;
  time_t last, second;
  Room *room;
  unsigned char input[CAP], msg[CAP], out[QUEUE];
  char name[NAME_BYTES + 1];
  FILE *download;
} Peer;

static Room rooms[ROOMS];
static Peer *peers;
static char session[KEY_LEN + 1];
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
  if (type == 'V' && p->outlen > MAX_MEDIA)
    return;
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
static void broadcast(Peer *p, int type, const void *data, int n) {
  for (Peer *q = peers; q < peers + CLIENTS; q++)
    if (q != p && q->room == p->room && q->active && !q->dead && q->name[0])
      message(q, type, p->seat, data, n);
}
static void drop(Peer *p) {
  if (p->room && p->name[0] && p->room->until)
    broadcast(p, 'L', NULL, 0);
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
    message(p, 'W', p->seat, p->room->title, (int)strlen(p->room->title));
    for (Peer *q = peers; q < peers + CLIENTS; q++)
      if (q != p && q->room == p->room && !q->dead && q->name[0])
        message(p, 'N', q->seat, q->name, (int)strlen(q->name));
  } else if (!p->name[0]) {
    p->dead = 1;
    return;
  } else if (type == 'H' && !n) {
    message(p, 'H', p->seat, NULL, 0);
    return;
  } else if (!((type == 'V' && n > 4 && m[0] == 255 && m[1] == 216) ||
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
    if (size > MAX_MEDIA + 1u - p->partial || (op >= 8 && (!fin || size > 125))) {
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
static void page(Peer *p) {
  reply(p, "200 OK", "Content-Type: text/html; charset=utf-8\r\n");
  queue(p, head, sizeof head - 1);
}
static void redirect(Peer *p) { reply(p, "303 See Other", "Location: /admin\r\n"); }
static void dashboard(Peer *p, int auth) {
  page(p);
  if (!auth) {
    print(p, "<main class=panel><h1>Room admin</h1><form class=row method=post action=/login>"
             "<input name=password type=password placeholder='Admin password' aria-label='Admin "
             "password' autocomplete=current-password required>"
             "<button>Sign in</button></form></main>");
    return;
  }
  print(p,
        "<main class=panel><h1>Meeting rooms</h1><form class=row method=post action=/create>"
        "<input type=hidden name=csrf value=%s><input name=title placeholder='Room name' "
        "aria-label='Room name' maxlength=48 required>"
        "<button>Create room</button></form><small>Share the key only with your guests. Rooms "
        "expire after 8 hours or a server restart. Replacing a key disconnects everyone.</small>",
        session);
  int count = 0;
  for (int i = 0; i < ROOMS; i++) {
    Room *r = rooms + i;
    if (!r->until)
      continue;
    count++;
    int used = 0;
    for (int j = 0; j < CLIENTS; j++)
      if (peers[j].room == r && !peers[j].dead)
        used++;
    print(p,
          "<article><div><strong>%s</strong><small>%d / 4 connected &middot; %ld min "
          "left</small><code>%s</code></div>"
          "<form method=post action=/manage class=row><input type=hidden name=csrf value=%s>"
          "<input type=hidden name=key value=%s><button class=plain name=act value=rotate>Replace "
          "key</button>"
          "<button class=end name=act value=end>End room</button></form></article>",
          r->title, used, (long)((r->until - time(NULL) + 59) / 60), r->key, session, r->key);
  }
  if (!count)
    print(p, "<article>No active rooms. Create one to get a session key.</article>");
  print(
      p,
      "<footer><a href=/admin>Refresh rooms</a><form method=post action=/logout><input type=hidden "
      "name=csrf value=%s><button class=plain>Sign out</button></form></footer></main>",
      session);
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
static void post(Peer *p, char *path, const char *body, int auth) {
  char val[512];
  if (!strcmp(path, "/login")) {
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
    expires = time(NULL) + 8 * 3600;
    char extra[256];
    snprintf(extra, sizeof extra,
             "Location: /admin\r\nSet-Cookie: pz=%s; Path=/; HttpOnly; SameSite=Strict; "
             "Max-Age=28800%s\r\n",
             session, production ? "; Secure" : "");
    reply(p, "303 See Other", extra);
    return;
  }
  if (!auth || !field(body, "csrf", val, sizeof val) || !equal(val, session)) {
    reply(p, "403 Forbidden", "");
    return;
  }
  if (!strcmp(path, "/logout")) {
    expires = 0;
    session[0] = 0;
    reply(p, "303 See Other", "Location: /admin\r\nSet-Cookie: pz=; Path=/; Max-Age=0\r\n");
    return;
  }
  if (!strcmp(path, "/create") && field(body, "title", val, 49)) {
    if (strpbrk(val, "<>&\"'") || strspn(val, " ") == strlen(val))
      goto invalid;
    for (char *s = val; *s; s++)
      if ((unsigned char)*s < 32)
        goto invalid;
    for (int i = 0; i < ROOMS; i++)
      if (!rooms[i].until) {
        strcpy(rooms[i].title, val);
        issue(rooms[i].key);
        rooms[i].until = time(NULL) + 8 * 3600;
        redirect(p);
        return;
      }
    reply(p, "409 Conflict", "");
    print(p, "All rooms are in use.");
    return;
  }
  if (!strcmp(path, "/manage") && field(body, "key", val, sizeof val)) {
    for (int i = 0; i < ROOMS; i++)
      if (rooms[i].until && equal(val, rooms[i].key)) {
        if (!field(body, "act", val, sizeof val))
          goto invalid;
        if (!strcmp(val, "rotate")) {
          Room copy = rooms[i];
          end_room(rooms + i);
          rooms[i] = copy;
          issue(rooms[i].key);
        } else if (!strcmp(val, "end"))
          end_room(rooms + i);
        else
          goto invalid;
        redirect(p);
        return;
      }
  }
invalid:
  reply(p, "400 Bad Request", "");
  print(
      p,
      "Invalid request. Use a short room name without HTML punctuation, or refresh the dashboard.");
}
static void upgrade(Peer *p, const char *key, const char *token) {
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
  print(p,
        "HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: "
        "websocket\r\nSec-WebSocket-Accept: %s\r\n\r\n",
        accept);
  p->seat = id;
  p->room = r;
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
  int auth = 0, length = 0, ws = 0;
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
    if (!strcasecmp(line, "Sec-WebSocket-Key"))
      key = v;
    if (!strcasecmp(line, "Upgrade") && !strcasecmp(v, "websocket"))
      ws = 1;
    if (!strcasecmp(line, "Authorization"))
      token = v;
    if (!strcasecmp(line, "Cookie") && expires > time(NULL)) {
      for (char *q = v; q && *q;) {
        while (*q == ' ')
          q++;
        if (!strncmp(q, "pz=", 3) && strcspn(q + 3, ";") == KEY_LEN &&
            !memcmp(q + 3, session, KEY_LEN))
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
  if (!strcmp(method, "POST"))
    post(p, path, req + hlen, auth);
  else if (strcmp(method, "GET"))
    reply(p, "405 Method Not Allowed", "");
  else if (!strcmp(path, "/") || !strncmp(path, "/?", 2)) {
    page(p);
    queue(p, landing, sizeof landing - 1);
  } else if (!strcmp(path, "/admin"))
    dashboard(p, auth);
  else if (!strcmp(path, "/health")) {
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
    upgrade(p, key, token);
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
  nonblock(listener);
  /* The desktop process also contains this server. Reserve its queues only
     when running in server mode. */
  peers = calloc(CLIENTS, sizeof *peers);
  if (!peers)
    return 2;
  for (;;) {
    struct pollfd fds[CLIENTS + 1] = {{listener, POLLIN, 0}};
    Peer *map[CLIENTS + 1];
    int count = 1;
    time_t now = time(NULL);
    for (int i = 0; i < ROOMS; i++)
      if (rooms[i].until && rooms[i].until <= now)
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
    int ready = poll(fds, count, 1000);
    if (ready < 0) {
      if (again())
        continue;
      return 3;
    }
    now = time(NULL);
    for (int i = 1; i < count; i++)
      if (fds[i].revents && !map[i]->dead)
        io(map[i], fds[i].revents, now);
    if (fds[0].revents & POLLIN) {
      Socket fd = accept(listener, NULL, NULL);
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
