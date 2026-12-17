#pragma once
#include "media.h"
#include <winhttp.h>
#include "diagnostics.h"
enum { STATUS = WM_APP + 1, REFRESH, ENABLE_UI, ROOM_CREATED };
typedef struct {
  WCHAR name[NAME_BYTES + 1];
  Frame *frame, *shown;
  int video, dirty;
} Tile;
typedef struct {
  HWND window;
  HANDLE frame_ready, camera_ready, decode_ready;
  volatile LONG hidden;
  volatile LONG repaint;
  CRITICAL_SECTION lock;
  Tile tiles[SEATS + 1]; /* last slot is local preview */
  Frame *capture_buffer, *decode_buffer;
  WCHAR room[96], key[KEY_LEN + 1];
  char name[NAME_BYTES + 1];
  int local_port, probe, pattern, diagnostics;
  volatile LONG metrics[METRIC_COUNT];
  volatile LONG leave, online, mic, cam, epoch;
  volatile LONG got_video, got_audio, direct, direct_video, direct_audio;
  BYTE jpeg[MAX_MEDIA];
  int pending;
} App;
extern App app;
static inline LONGLONG ticks(void) {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}
extern LONGLONG frequency;
static inline void measure(int metric, LONGLONG start) {
  InterlockedExchangeAdd(&app.metrics[metric], (LONG)((ticks() - start) * 1000000 / frequency));
}
void init_diagnostics(void);
void log_report(long room, int seat, DWORD ms, BYTE *packet);
DWORD WINAPI network(void *arg);
DWORD WINAPI camera_worker(void *arg);
void refresh(void);
void status(const WCHAR *text);
