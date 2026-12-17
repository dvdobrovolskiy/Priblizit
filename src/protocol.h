#pragma once
#define SEATS 4
#define KEY_LEN 32
#define MAX_MEDIA 65536
#define NAME_BYTES 64
#define SAMPLES 640 /* 40 ms, 16 kHz, mono signed 16-bit little-endian */
#define PCM_BYTES (2 * SAMPLES)
#define ENDPOINT "priblizit.dobrovolskiy.com"
/* One binary WebSocket message per event. Clients send [type,payload].
   Server stamps [type,seat,payload]. N=name, V=JPEG, A=PCM, C=camera off,
   L=left, H=heartbeat, W=welcome. D=private diagnostics, client to relay only. */
int server(int port, int external);
