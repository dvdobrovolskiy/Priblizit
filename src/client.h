#pragma once
#include "media.h"
#include <winhttp.h>
enum { STATUS = WM_APP + 1, REFRESH, ENABLE_UI, ROOM_CREATED };
typedef struct {
  WCHAR name[NAME_BYTES + 1];
  Frame frame;
  int video;
} Tile;
typedef struct {
  HWND window;
  CRITICAL_SECTION lock;
  Tile tiles[SEATS + 1]; /* last slot is local preview */
  WCHAR room[96], key[KEY_LEN + 1];
  char name[NAME_BYTES + 1];
  int local_port, probe;
  volatile LONG leave, online, mic, cam, epoch;
  volatile LONG got_video, got_audio;
  BYTE jpeg[MAX_MEDIA];
  int pending;
} App;
extern App app;
DWORD WINAPI network(void *arg);
DWORD WINAPI camera_worker(void *arg);
void refresh(void);
void status(const WCHAR *text);
