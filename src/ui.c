/* Native, double-buffered HUD inspired by the rd desktop client. */
#include "ui.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <stdio.h>

void choose_matrix_grid(int count, int w, int h, int *rows, int *cols);
View ui = {.note = L""};
#define BG RGB(9, 13, 26)
#define PANEL RGB(14, 20, 38)
#define INPUT RGB(19, 27, 50)
#define EDGE RGB(36, 80, 100)
#define DIM RGB(34, 46, 74)
#define CYAN RGB(25, 240, 255)
#define MAG RGB(255, 47, 216)
#define TEXTCOL RGB(220, 233, 248)
#define MUTED RGB(148, 166, 193)
#define ALERT RGB(255, 104, 141)
#define LIVE RGB(58, 244, 187)

int px(int n) { return MulDiv(n, ui.dpi, 96); }
static RECT rect(int x, int y, int w, int h) { return (RECT){x, y, x + w, y + h}; }
static void fill(HDC dc, RECT r, COLORREF c) {
  SetDCBrushColor(dc, c);
  FillRect(dc, &r, GetStockObject(DC_BRUSH));
}
static void border(HDC dc, RECT r, COLORREF c) {
  SetDCBrushColor(dc, c);
  FrameRect(dc, &r, GetStockObject(DC_BRUSH));
}
static void text(HDC dc, RECT r, HFONT font, COLORREF c, const WCHAR *s, int align) {
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, c);
  HGDIOBJ old = SelectObject(dc, font);
  DrawTextW(dc, s, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | align);
  SelectObject(dc, old);
}
static HFONT font(const WCHAR *name, int size, int weight) {
  return CreateFontW(-px(size), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY,
                     0, name);
}
static void brackets(HDC dc, RECT r, int size, COLORREF color) {
  int t = px(2), n = px(size);
  for (int i = 0; i < 4; i++) {
    fill(dc, rect(i & 1 ? r.right - n : r.left, i & 2 ? r.bottom - t : r.top, n, t), color);
    fill(dc, rect(i & 1 ? r.right - t : r.left, i & 2 ? r.bottom - n : r.top, t, n), color);
  }
}
static void line(HDC dc, int x, int y, int x2, int y2) {
  MoveToEx(dc, x, y, NULL);
  LineTo(dc, x2, y2);
}
static void disc(HDC dc, int x, int y, int r, COLORREF c) {
  HGDIOBJ old = SelectObject(dc, GetStockObject(DC_BRUSH)),
          pen = SelectObject(dc, GetStockObject(NULL_PEN));
  SetDCBrushColor(dc, c);
  Ellipse(dc, x - r, y - r, x + r + 1, y + r + 1);
  SelectObject(dc, pen);
  SelectObject(dc, old);
}
static void icon(HDC dc, int id, int x, int y, COLORREF color) {
  HPEN pen = CreatePen(PS_SOLID, max(1, px(2)), color);
  HGDIOBJ prev = SelectObject(dc, pen), brush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
  int a = px(9), b = px(6), c = px(3);
  switch (id) {
  case CAM:
    RoundRect(dc, x - a, y - b, x + c, y + b, c, c);
    line(dc, x + c, y - c, x + a, y - b);
    line(dc, x + a, y - b, x + a, y + b);
    line(dc, x + a, y + b, x + c, y + c);
    break;
  case MIC:
    RoundRect(dc, x - c, y - a, x + c, y + c, 2 * c, 2 * c);
    Arc(dc, x - b, y - b, x + b, y + b, x - b, y, x + b, y);
    line(dc, x, y + b, x, y + a);
    line(dc, x - c, y + a, x + c + 1, y + a);
    break;
  case LEAVE:
    Arc(dc, x - a, y - c, x + a, y + a, x + a, y + c, x - a, y + c);
    line(dc, x - a, y + c, x - b, y + c);
    line(dc, x + b, y + c, x + a, y + c);
    break;
  case FULL:
    for (int i = 0; i < 4; i++) {
      int dx = (i & 1) ? 1 : -1, dy = (i & 2) ? 1 : -1, k = ui.fullscreen ? c : a;
      line(dc, x + dx * k, y + dy * k, x + dx * (a + c - k), y + dy * k);
      line(dc, x + dx * k, y + dy * k, x + dx * k, y + dy * (a + c - k));
    }
    break;
  case FIT:
    Rectangle(dc, x - a, y - b, x + a, y + b);
    line(dc, x - b, y, x + b, y);
    line(dc, x - b, y, x - c, y - c);
    line(dc, x + b, y, x + c, y + c);
    break;
  case CREATE_ROOM:
    line(dc, x - a, y, x + a, y);
    line(dc, x, y - a, x, y + a);
    break;
  case COPY_KEY:
    Rectangle(dc, x - c, y - c, x + a, y + a);
    line(dc, x - a, y + b, x - a, y - a);
    line(dc, x - a, y - a, x + b, y - a);
    break;
  case JOIN:
    line(dc, x - a, y, x + a, y);
    line(dc, x + a, y, x + c, y - b);
    line(dc, x + a, y, x + c, y + b);
    break;
  }
  SelectObject(dc, prev);
  SelectObject(dc, brush);
  DeleteObject(pen);
}
static LRESULT CALLBACK hover(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
  (void)id;
  (void)data;
  if (msg == WM_MOUSEMOVE && !GetWindowLongPtrW(w, GWLP_USERDATA)) {
    TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, w, 0};
    TrackMouseEvent(&t);
    SetWindowLongPtrW(w, GWLP_USERDATA, 1);
    InvalidateRect(w, NULL, FALSE);
  } else if (msg == WM_MOUSELEAVE) {
    SetWindowLongPtrW(w, GWLP_USERDATA, 0);
    InvalidateRect(w, NULL, FALSE);
  } else if (msg == WM_SETCURSOR) {
    SetCursor(LoadCursor(NULL, IDC_HAND));
    return TRUE;
  }
  return DefSubclassProc(w, msg, wp, lp);
}
void draw_button(DRAWITEMSTRUCT *item) {
  int id = (int)item->CtlID;
  RECT r = item->rcItem;
  HDC dc = item->hDC;
  int hot = (int)GetWindowLongPtrW(item->hwndItem, GWLP_USERDATA);
  int focused = (item->itemState & ODS_FOCUS) && !(item->itemState & ODS_NOFOCUSRECT);
  int active = (id == CAM && app.cam) || (id == MIC && app.mic) || id == JOIN;
  COLORREF accent = id == LEAVE ? ALERT : CYAN;
  COLORREF bg = active ? accent : id == LEAVE ? RGB(66, 25, 48) : INPUT;
  COLORREF fg = active ? BG : id == LEAVE ? ALERT : TEXTCOL;
  if (hot || focused) {
    bg = active ? TEXTCOL : id == LEAVE ? ALERT : RGB(16, 68, 85);
    fg = (active || id == LEAVE) ? BG : CYAN;
  }
  if (item->itemState & ODS_SELECTED) {
    bg = MAG;
    fg = BG;
  }
  if (item->itemState & ODS_DISABLED) {
    bg = INPUT;
    fg = MUTED;
    accent = DIM;
  }
  fill(dc, r, PANEL);
  int cut = px(7), w = r.right - 1, h = r.bottom - 1;
  POINT pts[] = {{0, cut}, {cut, 0}, {w, 0}, {w, h - cut}, {w - cut, h}, {0, h}};
  HGDIOBJ brush = SelectObject(dc, GetStockObject(DC_BRUSH)),
          pen = SelectObject(dc, GetStockObject(DC_PEN));
  SetDCBrushColor(dc, bg);
  SetDCPenColor(dc, active || hot || focused || id == LEAVE ? accent : EDGE);
  Polygon(dc, pts, 6);
  SelectObject(dc, brush);
  SelectObject(dc, pen);
  WCHAR s[48];
  GetWindowTextW(item->hwndItem, s, 48);
  int compact = ui.width < px(780) && id >= CAM;
  if (compact)
    text(dc, r, ui.button, fg, s, DT_CENTER);
  else {
    SIZE size;
    HGDIOBJ old = SelectObject(dc, ui.button);
    GetTextExtentPoint32W(dc, s, lstrlenW(s), &size);
    SelectObject(dc, old);
    int x = (w - size.cx - px(29)) / 2;
    icon(dc, id, x + px(10), h / 2, fg);
    r.left = x + px(29);
    text(dc, r, ui.button, fg, s, DT_LEFT);
  }
  if (focused)
    fill(dc, rect(px(8), h - px(3), px(26), px(2)), MAG);
}
static void caption(int id, const WCHAR *s) {
  WCHAR current[48];
  GetWindowTextW(ui.controls[id], current, 48);
  if (wcscmp(current, s)) {
    SetWindowTextW(ui.controls[id], s);
    InvalidateRect(ui.controls[id], NULL, FALSE);
  }
}
void update_controls(void) {
  caption(CAM, app.cam ? L"Stop video" : L"Start video");
  caption(MIC, app.mic ? L"Mute" : L"Unmute");
  caption(FIT, ui.fit ? L"Fill" : L"Fit");
  caption(FULL, ui.fullscreen ? L"Restore" : L"Full screen");
  EnableWindow(ui.controls[COPY_KEY], app.online && !app.leave);
  EnableWindow(ui.controls[CAM], app.online && !app.leave);
  EnableWindow(ui.controls[MIC], app.online && !app.leave);
}
static RECT lobby(int width, int height) {
  return rect((width - px(474)) / 2, (height - px(408)) / 2, px(474), px(408));
}
static int button_width(int i) {
  int compact = ui.width < px(780);
  const int widths[] = {128, 116, 94, 105, 143, 125};
  const int narrow[] = {96, 78, 60, 50, 94, 82};
  return px((compact ? narrow : widths)[i - CAM]);
}
static RECT dock(void) {
  int total = px(16) + px(6) * (CONTROL_COUNT - CAM - 1);
  for (int i = CAM; i < CONTROL_COUNT; i++)
    total += button_width(i);
  return rect((ui.width - total) / 2, px(13), total, px(56));
}
void layout(HWND w) {
  RECT r;
  GetClientRect(w, &r);
  if (!r.right || !r.bottom)
    return;
  ui.width = r.right;
  ui.height = r.bottom;
  RECT p = lobby(r.right, r.bottom);
  for (int i = 1; i < CONTROL_COUNT; i++)
    ShowWindow(ui.controls[i], ((i >= CAM) == ui.busy) ? SW_SHOW : SW_HIDE);
  if (!ui.busy) {
    int x = p.left + px(32), y = p.top;
    MoveWindow(ui.controls[NAME], x + px(13), y + px(139), px(384), px(24), TRUE);
    MoveWindow(ui.controls[KEY], x + px(13), y + px(221), px(384), px(24), TRUE);
    MoveWindow(ui.controls[JOIN], x, y + px(289), px(200), px(46), TRUE);
    MoveWindow(ui.controls[CREATE_ROOM], x + px(210), y + px(289), px(200), px(46), TRUE);
  } else {
    RECT bar = dock();
    int x = bar.left + px(8);
    const int order[] = {MIC, CAM, COPY_KEY, FIT, FULL, LEAVE};
    for (int i = 0; i < CONTROL_COUNT - CAM; i++) {
      int id = order[i], width = button_width(id);
      MoveWindow(ui.controls[id], x, bar.top + px(8), width, px(40), TRUE);
      x += width + px(6);
    }
    update_controls();
  }
  InvalidateRect(w, NULL, FALSE);
}
void setup_view(HWND w) {
  ui.dpi = GetDpiForWindow(w);
  BOOL dark = TRUE;
  COLORREF cap = BG, fg = CYAN, edge = EDGE;
  DwmSetWindowAttribute(w, 20, &dark, sizeof dark);
  DwmSetWindowAttribute(w, 35, &cap, sizeof cap);
  DwmSetWindowAttribute(w, 36, &fg, sizeof fg);
  DwmSetWindowAttribute(w, 34, &edge, sizeof edge);
  ui.normal = font(L"Segoe UI", 17, 400);
  ui.title = font(L"Bahnschrift", 39, 700);
  ui.small = font(L"Bahnschrift", 13, 500);
  ui.mono = font(L"Consolas", 17, 400);
  ui.button = font(L"Bahnschrift", 15, 600);
  ui.edit = CreateSolidBrush(INPUT);
  const WCHAR *titles[] = {
      L"",       L"",      L"",    L"Join room",   L"Create room", L"Start video",
      L"Unmute", L"Leave", L"Fit", L"Full screen", L"Copy key"};
  for (int i = 1; i < CONTROL_COUNT; i++) {
    HWND control =
        CreateWindowExW(0, i <= KEY ? L"EDIT" : L"BUTTON", titles[i],
                        WS_CHILD | WS_TABSTOP | (i <= KEY ? ES_AUTOHSCROLL : BS_OWNERDRAW), 0, 0, 0,
                        0, w, (HMENU)(INT_PTR)i, NULL, NULL);
    ui.controls[i] = control;
    SendMessageW(control, WM_SETFONT, (WPARAM)(i == KEY ? ui.mono : ui.normal), TRUE);
    if (i <= KEY)
      SendMessageW(control, EM_SETLIMITTEXT, i == NAME ? 32 : 75, 0);
    else
      SetWindowSubclass(control, hover, 1, 0);
  }
  layout(w);
}
void fullscreen(HWND w) {
  if (!ui.busy)
    return;
  ui.fullscreen = !ui.fullscreen;
  if (ui.fullscreen) {
    ui.saved.length = sizeof ui.saved;
    GetWindowPlacement(w, &ui.saved);
    MONITORINFO mi = {.cbSize = sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
    RECT r = mi.rcMonitor;
    SetWindowLongPtrW(w, GWL_STYLE, GetWindowLongPtrW(w, GWL_STYLE) & ~WS_OVERLAPPEDWINDOW);
    SetWindowPos(w, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED);
  } else {
    SetWindowLongPtrW(w, GWL_STYLE, GetWindowLongPtrW(w, GWL_STYLE) | WS_OVERLAPPEDWINDOW);
    /* A call can end while the full-screen window is in the tray. */
    if (!IsWindowVisible(w))
      ui.saved.showCmd = SW_HIDE;
    SetWindowPlacement(w, &ui.saved);
    SetWindowPos(w, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
  }
  layout(w);
}
static void draw_lobby(HDC dc) {
  RECT p = lobby(ui.width, ui.height);
  fill(dc, rect(0, 0, ui.width, ui.height), BG);
  for (int y = px(12); y < ui.height; y += px(24))
    for (int x = px(12); x < ui.width; x += px(24))
      SetPixelV(dc, x, y, DIM);
  fill(dc, p, PANEL);
  border(dc, p, EDGE);
  brackets(dc, p, 16, CYAN);
  int x = p.left + px(32), y = p.top;
  RECT logo = rect(x, y + px(22), px(300), px(51));
  for (int i = 0; i < 4; i++) {
    RECT glow = logo;
    OffsetRect(&glow, (i % 2 ? 1 : -1) * px(1), (i / 2 ? 1 : -1) * px(1));
    text(dc, glow, ui.title, RGB(15, 76, 103), L"Priblizit", 0);
  }
  text(dc, logo, ui.title, CYAN, L"Priblizit", 0);
  text(dc, rect(x + px(190), y + px(31), px(220), px(32)), ui.small, MUTED, L"//   VIDEO ROOM",
       DT_RIGHT);
  fill(dc, rect(x, y + px(81), px(410), 1), EDGE);
  fill(dc, rect(x, y + px(80), px(71), px(3)), CYAN);
  fill(dc, rect(x + px(75), y + px(80), px(19), px(3)), MAG);
  for (int i = 0; i < 2; i++) {
    int top = y + px(100 + 82 * i);
    int focus = GetFocus() == ui.controls[NAME + i];
    text(dc, rect(x, top, px(410), px(22)), ui.small, focus ? CYAN : MUTED,
         i ? L"SESSION KEY    /    JOIN ONLY" : L"DISPLAY NAME", 0);
    RECT input = rect(x, top + px(27), px(410), px(46));
    fill(dc, input, INPUT);
    border(dc, input, focus ? CYAN : EDGE);
    if (focus)
      fill(dc, rect(x, input.bottom - px(2), px(26), px(2)), MAG);
  }
  text(dc, rect(x, y + px(348), px(410), px(36)), ui.small, ui.note[0] ? ALERT : MUTED,
       ui.note[0] ? ui.note : L"Camera and microphone are off when you join.", DT_CENTER);
}
static void frame(HDC dc, RECT r, Frame *image) {
  int w = r.right - r.left, h = r.bottom - r.top;
  int dw = w, dh = MulDiv(w, HEIGHT, WIDTH);
  if ((ui.fit && dh > h) || (!ui.fit && dh < h)) {
    dh = h;
    dw = MulDiv(h, WIDTH, HEIGHT);
  }
  if (ui.fit)
    fill(dc, r, BG);
  if (dw <= 0 || dh <= 0)
    return;
  int ox = r.left + (w - dw) / 2, oy = r.top + (h - dh) / 2;
  int left = max(ox, r.left), top = max(oy, r.top);
  int right = min(ox + dw, r.right), bottom = min(oy + dh, r.bottom);
  left = max(0, left);
  top = max(0, top);
  right = min(ui.width, right);
  bottom = min(ui.height, bottom);
  if (left >= right || top >= bottom)
    return;
  /* Flush GDI before writing
     pixels directly, then reuse repeated scanlines when magnifying. */
  GdiFlush();
  int last = -1;
  for (int y = top; y < bottom; y++) {
    int sy = (y - oy) * HEIGHT / dh;
    DWORD *out = ui.pixels + (size_t)y * ui.width + left;
    if (sy == last) {
      memcpy(out, out - ui.width, (right - left) * sizeof *out);
      continue;
    }
    last = sy;
    const BYTE *row = image->bgr[sy];
    unsigned step = (WIDTH << 16) / dw;
    unsigned src = (left - ox) * step;
    for (int x = left; x < right; x++, src += step) {
      const BYTE *p = row + (src >> 16) * 3;
      *out++ = p[0] | p[1] << 8 | p[2] << 16;
    }
  }
}
typedef struct {
  WCHAR name[NAME_BYTES + 1];
  Frame *frame;
} DisplayTile;

static void tile(HDC dc, DisplayTile *t, int id, RECT r, int inset) {
  int self = id == SEATS;
  int w = r.right - r.left, h = r.bottom - r.top;
  if (t->frame && (!self || app.cam))
    frame(dc, r, t->frame);
  else {
    fill(dc, r, INPUT);
    int x = (r.left + r.right) / 2, y = (r.top + r.bottom) / 2;
    int radius = min(px(44), min(w, h) / 5);
    disc(dc, x, y, radius + px(1), EDGE);
    disc(dc, x, y, radius, PANEL);
    if (self)
      icon(dc, CAM, x, y, CYAN);
    else {
      WCHAR initial[3] = {t->name[0], 0, 0};
      if (IS_HIGH_SURROGATE(initial[0]))
        initial[1] = t->name[1];
      text(dc, r, ui.title, CYAN, initial, DT_CENTER);
    }
    if (!inset && h > px(210))
      text(dc, rect(r.left, y + radius + px(11), w, px(26)), ui.normal, TEXTCOL,
           self
               ? (app.online ? (app.cam ? L"Starting camera..." : L"Camera off") : L"Connecting...")
               : t->name,
           DT_CENTER);
  }
  if (inset) {
    border(dc, r, EDGE);
    brackets(dc, r, 10, CYAN);
  }
  const WCHAR *name = self ? (app.mic ? L"You" : L"You  /  muted") : t->name;
  SIZE sz;
  HGDIOBJ old = SelectObject(dc, ui.small);
  GetTextExtentPoint32W(dc, name, lstrlenW(name), &sz);
  SelectObject(dc, old);
  RECT tag = rect(r.left + px(9), r.bottom - px(34), min(w - px(18), sz.cx + px(22)), px(25));
  fill(dc, tag, BG);
  fill(dc, rect(tag.left, tag.top, px(2), px(25)), self ? MAG : CYAN);
  InflateRect(&tag, -px(8), 0);
  text(dc, tag, ui.small, TEXTCOL, name, 0);
}
static void draw_call(HDC dc) {
  int w = ui.width, h = ui.height;
  fill(dc, rect(0, 0, w, h), BG);
  /* Swap only on the UI thread. The producers always write the back
     buffer, so scaling and drawing never block capture or reception. */
  DisplayTile display[SEATS + 1];
  WCHAR room[96];
  EnterCriticalSection(&app.lock);
  wcscpy(room, app.room);
  for (int i = 0; i <= SEATS; i++) {
    Tile *t = &app.tiles[i];
    if (t->dirty) {
      Frame *prev = t->shown;
      t->shown = t->frame;
      t->frame = prev;
      t->dirty = 0;
    }
    wcscpy(display[i].name, t->name);
    display[i].frame = t->video ? t->shown : NULL;
  }
  LeaveCriticalSection(&app.lock);
  int slots[SEATS + 1], n = 0;
  for (int i = 0; i < SEATS; i++)
    if (display[i].name[0])
      slots[n++] = i;
  int total = n + 1;
  int pip = n == 1 || n == 2;
  if (!pip)
    slots[n++] = SEATS;
  int rows, cols;
  choose_matrix_grid(n, w, h, &rows, &cols);
  for (int i = 0; i < n; i++) {
    int col = i % cols, row = i / cols;
    RECT cell = {w * col / cols, h * row / rows, w * (col + 1) / cols, h * (row + 1) / rows};
    if (col)
      cell.left += px(2);
    if (row)
      cell.top += px(2);
    tile(dc, &display[slots[i]], slots[i], cell, 0);
  }
  if (pip) {
    int width = min(min(w / 4, px(264)), h / 2), height = width * HEIGHT / WIDTH;
    tile(dc, &display[SEATS], SEATS, rect(w - width - px(14), h - height - px(14), width, height),
         1);
  }
  RECT bar = dock();
  fill(dc, bar, PANEL);
  border(dc, bar, EDGE);
  brackets(dc, bar, 8, CYAN);
  WCHAR summary[160];
  if (app.online) {
    if (!ui.started)
      ui.started = GetTickCount64();
    unsigned secs = (unsigned)((GetTickCount64() - ui.started) / 1000);
    int direct = app.direct;
    const WCHAR *route = total == 1            ? L""
                         : !direct             ? L"    /    Relay"
                         : direct >= total - 1 ? L"    /    P2P"
                                               : L"    /    Mixed";
    swprintf(summary, 160, L"%u:%02u    /    %d of 4%ls    /    %ls", secs / 60, secs % 60, total,
             route, room);
  } else
    wcscpy(summary, L"Connecting...");
  SIZE size;
  HGDIOBJ old = SelectObject(dc, ui.small);
  GetTextExtentPoint32W(dc, summary, lstrlenW(summary), &size);
  SelectObject(dc, old);
  int infoWidth = min(size.cx + px(39), w - px(26));
  int infoY = infoWidth + px(26) < bar.left ? bar.top : bar.bottom + px(7);
  RECT info = rect(px(13), infoY, infoWidth, px(27));
  fill(dc, info, BG);
  disc(dc, info.left + px(14), info.top + px(13), px(4), app.online ? LIVE : MAG);
  info.left += px(27);
  info.right -= px(7);
  text(dc, info, ui.small, TEXTCOL, summary, 0);
  if (ui.note[0] && wcscmp(ui.note, L"Connected") && wcscmp(ui.note, L"Connecting...")) {
    RECT note = rect((w - min(px(430), w - px(24))) / 2, max(bar.bottom, info.bottom) + px(5),
                     min(px(430), w - px(24)), px(26));
    fill(dc, note, BG);
    text(dc, note, ui.small, CYAN, ui.note, DT_CENTER);
  }
}
static void discard_buffer(void) {
  if (ui.buffer) {
    SelectObject(ui.buffer, ui.original);
    DeleteObject(ui.bitmap);
    DeleteDC(ui.buffer);
    ui.buffer = NULL;
  }
}
void paint(HWND w, HDC target) {
  if (!ui.width || !ui.height || IsIconic(w))
    return;
  BITMAP old;
  if (ui.buffer && GetObjectW(ui.bitmap, sizeof old, &old) &&
      (old.bmWidth != ui.width || old.bmHeight != ui.height))
    discard_buffer();
  if (!ui.buffer) {
    ui.buffer = CreateCompatibleDC(target);
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = ui.width;
    info.bmiHeader.biHeight = -ui.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    ui.bitmap = CreateDIBSection(target, &info, DIB_RGB_COLORS, (void **)&ui.pixels, NULL, 0);
    if (!ui.bitmap || !ui.buffer) {
      if (ui.bitmap)
        DeleteObject(ui.bitmap);
      if (ui.buffer)
        DeleteDC(ui.buffer);
      ui.buffer = NULL;
      return;
    }
    ui.original = SelectObject(ui.buffer, ui.bitmap);
  }
  LONGLONG start = ticks();
  if (ui.busy)
    draw_call(ui.buffer);
  else
    draw_lobby(ui.buffer);
  BitBlt(target, 0, 0, ui.width, ui.height, ui.buffer, 0, 0, SRCCOPY);
  if (ui.busy) {
    measure(PAINT_US, start);
    InterlockedIncrement(&app.metrics[PAINTS]);
  }
}
void destroy_view(void) {
  discard_buffer();
  DeleteObject(ui.normal);
  DeleteObject(ui.title);
  DeleteObject(ui.mono);
  DeleteObject(ui.button);
  DeleteObject(ui.small);
  DeleteObject(ui.edit);
}
