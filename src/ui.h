#pragma once
#include "client.h"
enum { NAME = 1, KEY, JOIN, CREATE_ROOM, CAM, MIC, LEAVE, FIT, FULL, COPY_KEY, CONTROL_COUNT };
typedef struct {
  HWND controls[CONTROL_COUNT];
  HFONT normal, title, small, mono, button;
  HBRUSH edit;
  HDC buffer;
  HBITMAP bitmap, original;
  DWORD *pixels;
  int width, height, dpi, busy, fullscreen, fit;
  WINDOWPLACEMENT saved;
  ULONGLONG started;
  const WCHAR *note;
} View;
extern View ui;
int px(int n);
void setup_view(HWND w);
void destroy_view(void);
void layout(HWND w);
void paint(HWND w, HDC target);
void draw_button(DRAWITEMSTRUCT *item);
void fullscreen(HWND w);
void update_controls(void);
