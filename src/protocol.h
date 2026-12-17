#pragma once
#define SEATS 4
#define KEY_LEN 32
#define MAX_MEDIA 65536
#define NAME_BYTES 64
#define SAMPLES 640 /* 40 ms, 16 kHz, mono signed 16-bit little-endian */
#define PCM_BYTES (2 * SAMPLES)
/* UDP rendezvous shares the local TCP port in test mode. Public clients
   contact the published UDP port on ENDPOINT. No media goes to this port. */
#define DIRECT_PORT 43879
enum {
  ADDRESS_BYTES = 6,
  PAIR_KEY = 32,
  OFFER_BYTES = 2 * ADDRESS_BYTES + PAIR_KEY,
  CHALLENGE_BYTES = 16,
  BIND_BYTES = 4 + KEY_LEN + ADDRESS_BYTES + CHALLENGE_BYTES
};
#define ENDPOINT "priblizit.dobrovolskiy.com"
/* One binary WebSocket message per event. Clients send [type,payload].
   Server stamps [type,seat,payload]. N=name, V=JPEG, A=PCM, C=camera off,
   L=left, H=heartbeat, W=welcome. D=private diagnostics, client to relay only. */
/* Opt-in P2P v1: server sends P(seat, observed IPv4:port, optional LAN
   candidate, fresh pair key). Lowercase a/v are relay media preceded by a
   destination seat mask. Legacy clients always receive uppercase A/V. */
int server(int port, int external);
