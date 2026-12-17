/* Native IPv4 UDP peer transport. Signalling and membership stay on WSS. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <bcrypt.h>
#include "direct.h"
#include <stdlib.h>

/* One authenticated fragment fits in 1184 bytes. The nonce is the header:
   sender seat, type, fragment index, version, message serial, total bytes.
   Pair keys are fresh on every introduction and serials never wrap. */
enum { CHUNK = 1152, HEADER = 12, TAG = 16, PACKET_MAX = HEADER + CHUNK + TAG };
typedef struct {
  DWORD serial, size;
  ULONGLONG parts;
} Assembly;
typedef struct {
  BCRYPT_KEY_HANDLE key;
  struct sockaddr_in public_addr, lan, route;
  DWORD serial, last_query, last_reply, probe, sent, delivered, received, snapshot;
  ULONGLONG confirmed, retry;
  int paused;
  Assembly video, audio;
  BYTE jpeg[MAX_MEDIA], pcm[PCM_BYTES];
} Link;

struct Direct {
  SOCKET fd;
  struct sockaddr_in server;
  BYTE registration[BIND_BYTES];
  CRITICAL_SECTION lock;
  BCRYPT_ALG_HANDLE aes;
  HANDLE thread;
  volatile LONG stop;
  ReceiveMedia deliver;
  void *call;
  int seat;
  unsigned members;
  Link links[SEATS];
};

static int same(const struct sockaddr_in *a, const struct sockaddr_in *b) {
  return a->sin_port && a->sin_port == b->sin_port && a->sin_addr.s_addr == b->sin_addr.s_addr;
}
static void address(struct sockaddr_in *a, const BYTE *data) {
  a->sin_family = AF_INET;
  memcpy(&a->sin_addr, data, 4);
  memcpy(&a->sin_port, data + 4, 2);
}
static int private_network(const BYTE *ip) {
  return ip[0] == 10 || (ip[0] == 172 && (ip[1] & 240) == 16) || (ip[0] == 192 && ip[1] == 168);
}
static void clear_link(Link *l) {
  if (l->key)
    BCryptDestroyKey(l->key);
  SecureZeroMemory(l, sizeof *l);
}
static void count_routes(Direct *d, ULONGLONG now) {
  int active = 0;
  for (int i = 0; i < SEATS; i++) {
    Link *l = &d->links[i];
    active += l->confirmed && now - l->confirmed < 1700 && now >= l->retry;
  }
  InterlockedExchange(&app.direct, active);
}
void direct_signal(Direct *d, int seat, int type, const BYTE *data, int n) {
  if (!d || seat == d->seat)
    return;
  EnterCriticalSection(&d->lock);
  Link *l = &d->links[seat];
  if (type == 'N' || type == 'L') {
    clear_link(l);
    if (type == 'N')
      d->members |= 1u << seat;
    else
      d->members &= ~(1u << seat);
  } else if (type == 'C' || type == 'S') {
    l->paused = type == 'C';
  } else if (type == 'P' && n == OFFER_BYTES && (d->members & (1u << seat))) {
    clear_link(l);
    address(&l->public_addr, data);
    const BYTE *local = d->registration + 4 + KEY_LEN;
    const BYTE *lan = data + ADDRESS_BYTES;
    /* Only consider a LAN candidate on our own private subnet. The relay
       discloses it solely to participants sharing a public IPv4 address. */
    if (private_network(local) && !memcmp(local, lan, 3) && lan[3] && lan[3] != 255 && lan[4] >= 4)
      address(&l->lan, lan);
    if (BCryptGenerateSymmetricKey(d->aes, &l->key, NULL, 0, (BYTE *)data + 2 * ADDRESS_BYTES,
                                   PAIR_KEY, 0) < 0)
      l->key = NULL;
  }
  count_routes(d, GetTickCount64());
  LeaveCriticalSection(&d->lock);
}
static int crypt_packet(Link *l, BYTE *packet, BYTE *plain, int n, int encrypt) {
  BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
  BCRYPT_INIT_AUTH_MODE_INFO(info);
  info.pbNonce = packet;
  info.cbNonce = HEADER;
  info.pbTag = packet + HEADER + n;
  info.cbTag = TAG;
  ULONG used = 0;
  NTSTATUS status =
      encrypt ? BCryptEncrypt(l->key, plain, n, &info, NULL, 0, packet + HEADER, n, &used, 0)
              : BCryptDecrypt(l->key, packet + HEADER, n, &info, NULL, 0, plain, n, &used, 0);
  return status >= 0 && used == (ULONG)n;
}
static int send_packet(Direct *d, Link *l, const struct sockaddr_in *to, int type, const BYTE *data,
                       DWORD size) {
  if (!l->key || l->serial == MAXDWORD || !to->sin_port)
    return 0;
  BYTE packet[PACKET_MAX] = {(BYTE)d->seat, (BYTE)type, 0, 1};
  l->serial++;
  memcpy(packet + 4, &l->serial, 4);
  memcpy(packet + 8, &size, 4);
  for (DWORD pos = 0; pos < size; pos += CHUNK) {
    int n = (int)min(size - pos, CHUNK);
    packet[2] = (BYTE)(pos / CHUNK);
    int bytes = HEADER + n + TAG;
    if (!crypt_packet(l, packet, (BYTE *)data + pos, n, 1) ||
        sendto(d->fd, (char *)packet, bytes, 0, (const struct sockaddr *)to, sizeof *to) != bytes)
      return 0;
  }
  return 1;
}
unsigned direct_send(Direct *d, int type, const BYTE *data, int n) {
  EnterCriticalSection(&d->lock);
  unsigned relay = d->members;
  ULONGLONG now = GetTickCount64();
  for (int i = 0; i < SEATS; i++) {
    Link *l = &d->links[i];
    if (!(relay & (1u << i)) || !l->confirmed || now - l->confirmed >= 1700 || now < l->retry)
      continue;
    if (send_packet(d, l, &l->route, type, data, n)) {
      l->sent++;
      relay &= ~(1u << i);
      InterlockedExchangeAdd(&app.metrics[DIRECT_TX], n);
    } else {
      l->confirmed = 0;
      l->retry = now + 5000;
    }
  }
  LeaveCriticalSection(&d->lock);
  return relay;
}

static void read_packet(Direct *d, BYTE *packet, int bytes, const struct sockaddr_in *from) {
  if (bytes < HEADER + TAG + 1 || bytes > PACKET_MAX || packet[0] >= SEATS || packet[3] != 1)
    return;
  int id = packet[0], type = packet[1], part = packet[2];
  Link *l = &d->links[id];
  if (!l->key || (!same(&l->public_addr, from) && !same(&l->lan, from)))
    return;
  DWORD serial, size;
  memcpy(&serial, packet + 4, 4);
  memcpy(&size, packet + 8, 4);
  DWORD pos = part * CHUNK;
  int n = bytes - HEADER - TAG;
  BYTE plain[CHUNK];
  if (!serial || !size || size > MAX_MEDIA || pos >= size || n != (int)min(size - pos, CHUNK) ||
      !crypt_packet(l, packet, plain, n, 0))
    return;
  if (type == 'Q' && size == 4 && serial > l->last_query) {
    l->last_query = serial;
    memcpy(plain + 4, &l->received, 4);
    send_packet(d, l, from, 'R', plain, 8);
    return;
  }
  if (type == 'R' && size == 8 && serial > l->last_reply) {
    DWORD probe, received;
    memcpy(&probe, plain, 4);
    memcpy(&received, plain + 4, 4);
    if (!probe || probe != l->probe)
      return;
    l->last_reply = serial;
    ULONGLONG now = GetTickCount64();
    /* Compare complete frames over an interval. Fall back on sustained
       losses or a path that passes probes but drops full-size datagrams. */
    DWORD sent = l->sent - l->snapshot, got = received - l->delivered;
    if (sent >= 8 && got + 2 < sent && got * 5 < sent * 4)
      l->retry = now + 10000;
    l->snapshot = l->sent;
    l->delivered = received;
    l->route = *from;
    l->confirmed = now;
    count_routes(d, now);
    return;
  }
  if (!((type == 'V' && !l->paused && size >= 5) || (type == 'A' && size == PCM_BYTES)))
    return;
  Assembly *a = type == 'V' ? &l->video : &l->audio;
  BYTE *dst = type == 'V' ? l->jpeg : l->pcm;
  if (serial < a->serial)
    return;
  if (serial > a->serial) {
    a->serial = serial;
    a->size = size;
    a->parts = 0;
  }
  ULONGLONG bit = 1ULL << part;
  if (size != a->size || (a->parts & bit))
    return;
  memcpy(dst + pos, plain, n);
  a->parts |= bit;
  if (a->parts == (1ULL << ((size + CHUNK - 1) / CHUNK)) - 1) {
    l->received++;
    InterlockedExchangeAdd(&app.metrics[DIRECT_RX], size);
    d->deliver(d->call, id, type, dst, (int)size);
  }
}

static void register_mapping(Direct *d) {
  sendto(d->fd, (char *)d->registration, BIND_BYTES, 0, (const struct sockaddr *)&d->server,
         sizeof d->server);
}
static DWORD WINAPI udp_worker(void *arg) {
  Direct *d = arg;
  ULONGLONG next = 0, mapping = 0;
  unsigned attempts = 0;
  while (!d->stop) {
    ULONGLONG now = GetTickCount64();
    if (now >= mapping) {
      register_mapping(d);
      mapping = now + (attempts++ < 2 ? 1100 : 12000);
    }
    if (now >= next) {
      EnterCriticalSection(&d->lock);
      for (int i = 0; i < SEATS; i++) {
        Link *l = &d->links[i];
        if (!l->key)
          continue;
        l->probe++;
        if (l->confirmed && now - l->confirmed < 1700)
          send_packet(d, l, &l->route, 'Q', (BYTE *)&l->probe, 4);
        else {
          send_packet(d, l, &l->public_addr, 'Q', (BYTE *)&l->probe, 4);
          if (l->lan.sin_port && !same(&l->lan, &l->public_addr))
            send_packet(d, l, &l->lan, 'Q', (BYTE *)&l->probe, 4);
        }
      }
      count_routes(d, now);
      LeaveCriticalSection(&d->lock);
      next = now + 500;
    }
    WSAPOLLFD pollfd = {d->fd, POLLIN, 0};
    int ready = WSAPoll(&pollfd, 1, 100);
    if (ready < 0)
      break;
    if (!ready)
      continue;
    struct sockaddr_in from = {0};
    int len = sizeof from;
    BYTE data[PACKET_MAX + 1];
    int n = recvfrom(d->fd, (char *)data, sizeof data, 0, (struct sockaddr *)&from, &len);
    if (n <= 0)
      continue;
    if (n == 4 + CHALLENGE_BYTES && same(&from, &d->server) && !memcmp(data, "PZ02", 4)) {
      memcpy(d->registration + BIND_BYTES - CHALLENGE_BYTES, data + 4, CHALLENGE_BYTES);
      register_mapping(d);
    } else {
      EnterCriticalSection(&d->lock);
      read_packet(d, data, n, &from);
      LeaveCriticalSection(&d->lock);
    }
  }
  return 0;
}
void direct_close(Direct *d) {
  if (!d)
    return;
  if (d->thread) {
    InterlockedExchange(&d->stop, 1);
    WaitForSingleObject(d->thread, INFINITE);
    CloseHandle(d->thread);
  }
  for (int i = 0; i < SEATS; i++)
    clear_link(&d->links[i]);
  if (d->aes)
    BCryptCloseAlgorithmProvider(d->aes, 0);
  if (d->fd != INVALID_SOCKET)
    closesocket(d->fd);
  DeleteCriticalSection(&d->lock);
  free(d);
  WSACleanup();
  InterlockedExchange(&app.direct, 0);
}
Direct *direct_open(const WCHAR *token, int seat, ReceiveMedia deliver, void *call) {
  if (!token || wcslen(token) != KEY_LEN)
    return NULL;
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa))
    return NULL;
  Direct *d = calloc(1, sizeof *d);
  if (!d) {
    WSACleanup();
    return NULL;
  }
  InitializeCriticalSection(&d->lock);
  d->fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  d->seat = seat;
  d->call = call;
  d->deliver = deliver;
  if (d->fd == INVALID_SOCKET ||
      BCryptOpenAlgorithmProvider(&d->aes, BCRYPT_AES_ALGORITHM, NULL, 0) < 0 ||
      BCryptSetProperty(d->aes, BCRYPT_CHAINING_MODE, (BYTE *)BCRYPT_CHAIN_MODE_GCM,
                        sizeof BCRYPT_CHAIN_MODE_GCM, 0) < 0)
    goto fail;
  struct addrinfo hints = {0}, *result = NULL;
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  if (getaddrinfo(app.local_port ? "127.0.0.1" : ENDPOINT, NULL, &hints, &result))
    goto fail;
  d->server = *(struct sockaddr_in *)result->ai_addr;
  freeaddrinfo(result);
  d->server.sin_port = htons(app.local_port ? app.local_port : DIRECT_PORT);
  struct sockaddr_in local = {0};
  local.sin_family = AF_INET;
  /* A temporary connected socket selects the interface without filtering
     inbound datagrams on the actual peer socket. No data is sent here. */
  SOCKET route = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (route == INVALID_SOCKET)
    goto fail;
  int len = sizeof local;
  int error = connect(route, (struct sockaddr *)&d->server, sizeof d->server) ||
              getsockname(route, (struct sockaddr *)&local, &len);
  closesocket(route);
  if (error)
    goto fail;
  local.sin_port = 0;
  u_long nonblocking = 1;
  if (bind(d->fd, (struct sockaddr *)&local, sizeof local) ||
      getsockname(d->fd, (struct sockaddr *)&local, &len) ||
      ioctlsocket(d->fd, FIONBIO, &nonblocking))
    goto fail;
  int bytes = 512 * 1024;
  setsockopt(d->fd, SOL_SOCKET, SO_RCVBUF, (char *)&bytes, sizeof bytes);
  BOOL reset = FALSE;
  DWORD returned;
  WSAIoctl(d->fd, SIO_UDP_CONNRESET, &reset, sizeof reset, NULL, 0, &returned, NULL, NULL);
  memcpy(d->registration, "PZ01", 4);
  for (int i = 0; i < KEY_LEN; i++)
    d->registration[4 + i] = (BYTE)token[i];
  BYTE *lan = d->registration + 4 + KEY_LEN;
  memcpy(lan, &local.sin_addr, 4);
  memcpy(lan + 4, &local.sin_port, 2);
  d->thread = CreateThread(NULL, 0, udp_worker, d, 0, NULL);
  if (d->thread)
    return d;
fail:
  direct_close(d);
  return NULL;
}
