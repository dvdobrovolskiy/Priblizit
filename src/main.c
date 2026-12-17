#include "client.h"
#include <shellapi.h>
#include <stdlib.h>
#include <stdio.h>
#include <wchar.h>

#include "ui.h"
enum { CLOCK_TIMER = 1, NOTE_TIMER, VIDEO_TIMER };
enum { TRAY_EVENT = WM_APP + 5, TRAY_SHOW = 101, TRAY_QUIT };
static NOTIFYICONDATAW tray;
static UINT taskbar_created;
static int tray_state = -1;

static int update_tray(int force) {
  int state = !ui.busy ? 0 : app.leave ? 1 : !app.online ? 2 : 4 | (app.mic << 1) | app.cam;
  if (!force && state == tray_state)
    return 1;
  if (state < 4)
    wcscpy(tray.szTip, state == 0   ? L"Priblizit"
                       : state == 1 ? L"Priblizit - Leaving"
                                    : L"Priblizit - Connecting");
  else
    swprintf(tray.szTip, ARRAYSIZE(tray.szTip), L"Priblizit - In call\nMic %ls / Camera %ls",
             state & 2 ? L"on" : L"off", state & 1 ? L"on" : L"off");
  /* Explorer forgets the icon on restart. Never hide without a way back. */
  if (Shell_NotifyIconW(NIM_MODIFY, &tray) || Shell_NotifyIconW(NIM_ADD, &tray)) {
    tray_state = state;
    return 1;
  }
  tray_state = -1;
  return 0;
}

static void show_app(HWND w) {
  ShowWindow(w, IsIconic(w) ? SW_RESTORE : SW_SHOW);
  SetForegroundWindow(w);
}

static void tray_menu(HWND w) {
  POINT pt;
  if (!GetCursorPos(&pt))
    return;
  HMENU menu = CreatePopupMenu();
  if (!menu)
    return;
  AppendMenuW(menu, MF_STRING, TRAY_SHOW, L"Show Priblizit");
  SetMenuDefaultItem(menu, TRAY_SHOW, FALSE);
  if (ui.busy && !app.leave) {
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, LEAVE, L"Leave call");
  }
  AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
  AppendMenuW(menu, MF_STRING, TRAY_QUIT, L"Quit");
  SetForegroundWindow(w);
  int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, pt.x, pt.y, 0, w, NULL);
  DestroyMenu(menu);
  PostMessageW(w, WM_NULL, 0, 0);
  if (cmd)
    SendMessageW(w, WM_COMMAND, cmd, 0);
}

static void set_camera(int on) {
  EnterCriticalSection(&app.lock);
  InterlockedIncrement(&app.epoch);
  app.cam = on;
  SetEvent(app.camera_ready);
  SetEvent(app.frame_ready);
  app.tiles[SEATS].video = 0;
  app.pending = 0;
  LeaveCriticalSection(&app.lock);
}

static int copy_key(HWND w) {
  HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, sizeof app.key);
  if (!data)
    return 0;
  void *buf = GlobalLock(data);
  if (!buf) {
    GlobalFree(data);
    return 0;
  }
  memcpy(buf, app.key, sizeof app.key);
  GlobalUnlock(data);
  if (OpenClipboard(w)) {
    int ok = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
    CloseClipboard();
    if (ok)
      return 1;
  }
  GlobalFree(data);
  return 0;
}
static void join(HWND w, int create) {
  WCHAR name[65], key[80];
  GetWindowTextW(ui.controls[NAME], name, 65);
  if (create)
    key[0] = 0;
  else
    GetWindowTextW(ui.controls[KEY], key, 80);
  int n = 0;
  for (int i = 0; key[i]; i++) {
    if (iswspace(key[i]))
      continue;
    if (!iswxdigit(key[i]) || n == KEY_LEN) {
      n = 0;
      break;
    }
    app.key[n++] = towlower(key[i]);
  }
  app.key[n] = 0;
  if (!create && n != KEY_LEN) {
    status(L"Paste the 32-character session key from your host.");
    return;
  }
  if (create && !name[wcsspn(name, L" ")])
    wcscpy(name, L"Host");
  if (!name[wcsspn(name, L" ")] ||
      !WideCharToMultiByte(CP_UTF8, 0, name, -1, app.name, sizeof app.name, NULL, NULL)) {
    status(L"Enter a short display name.");
    return;
  }
  ui.busy = 1;
  ui.started = 0;
  SetTimer(w, CLOCK_TIMER, 1000, NULL);
  SetTimer(w, VIDEO_TIMER, 31, NULL);
  app.leave = 0;
  app.mic = 0;
  app.cam = 0;
  ui.note = create ? L"Creating room..." : L"Connecting...";
  layout(w);
  SetFocus(ui.controls[FIT]);
  HANDLE h = CreateThread(NULL, 0, network, NULL, 0, NULL);
  if (h)
    CloseHandle(h);
  else {
    KillTimer(w, CLOCK_TIMER);
    KillTimer(w, VIDEO_TIMER);
    ui.busy = 0;
    ui.note = L"Unable to start connection";
    layout(w);
  }
}
static LRESULT CALLBACK window_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
  if (taskbar_created && msg == taskbar_created) {
    if (!update_tray(1) && !IsWindowVisible(w))
      ShowWindow(w, SW_SHOWNOACTIVATE);
    return 0;
  }
  switch (msg) {
  case WM_CREATE:
    app.window = w;
    setup_view(w);
    taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    tray.cbSize = sizeof tray;
    tray.hWnd = w;
    tray.uID = 1;
    tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    tray.uCallbackMessage = TRAY_EVENT;
    tray.hIcon = (HICON)GetClassLongPtrW(w, GCLP_HICON);
    update_tray(1);
    return 0;
  case TRAY_EVENT:
    if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_LBUTTONDBLCLK || LOWORD(lp) == NIN_KEYSELECT)
      show_app(w);
    else if (LOWORD(lp) == WM_RBUTTONUP)
      tray_menu(w);
    return 0;
  case WM_SHOWWINDOW:
    InterlockedExchange(&app.hidden, !wp);
    if (wp)
      SetEvent(app.decode_ready);
    return 0;
  case WM_SYSCOMMAND:
    if ((wp & 0xFFF0) == SC_MINIMIZE && update_tray(1)) {
      ShowWindow(w, SW_HIDE);
      return 0;
    }
    break;
  case WM_CLOSE:
    if (ui.busy) {
      InterlockedExchange(&app.mic, 0);
      set_camera(0);
      update_controls();
    }
    ShowWindow(w, update_tray(1) ? SW_HIDE : SW_MINIMIZE);
    return 0;
  case WM_QUERYENDSESSION:
    return TRUE;
  case WM_ENDSESSION:
    if (wp)
      DestroyWindow(w);
    return 0;
  case WM_CTLCOLOREDIT:
    SetBkColor((HDC)wp, RGB(19, 27, 50));
    SetTextColor((HDC)wp, RGB(220, 233, 248));
    return (LRESULT)ui.edit;
  case WM_GETMINMAXINFO: {
    MINMAXINFO *m = (MINMAXINFO *)lp;
    int dpi = ui.dpi ? ui.dpi : 96;
    m->ptMinTrackSize.x = MulDiv(560, dpi, 96);
    m->ptMinTrackSize.y = MulDiv(515, dpi, 96);
    return 0;
  }
  case WM_SIZE:
    if (ui.controls[NAME])
      layout(w);
    return 0;
  case WM_COMMAND:
    if (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS) {
      InvalidateRect(w, NULL, FALSE);
      return 0;
    }
    if (HIWORD(wp) != BN_CLICKED)
      return 0;
    switch (LOWORD(wp)) {
    case TRAY_SHOW:
      show_app(w);
      return 0;
    case TRAY_QUIT:
      DestroyWindow(w);
      return 0;
    case JOIN:
    case CREATE_ROOM:
      if (!ui.busy)
        join(w, LOWORD(wp) == CREATE_ROOM);
      break;
    case COPY_KEY:
      if (app.online)
        ui.note = copy_key(w) ? L"Session key copied. Share it with your guests."
                              : L"Could not open clipboard. Try again.";
      break;
    case FIT:
      ui.fit = !ui.fit;
      break;
    case FULL:
      fullscreen(w);
      break;
    case LEAVE:
      InterlockedExchange(&app.leave, 1);
      SetEvent(app.frame_ready);
      InterlockedExchange(&app.cam, 0);
      InterlockedExchange(&app.mic, 0);
      ui.note = L"Leaving...";
      break;
    case MIC:
      if (app.online && !app.leave) {
        InterlockedExchange(&app.mic, !app.mic);
        ui.note = app.mic ? L"Microphone on" : L"Muted";
      }
      break;
    case CAM:
      if (app.online && !app.leave) {
        set_camera(!app.cam);
        ui.note = app.cam ? L"Camera on" : L"Camera off";
      }
      break;
    }
    SetTimer(w, NOTE_TIMER, 2700, NULL);
    refresh();
    return 0;
  case WM_DRAWITEM:
    draw_button((DRAWITEMSTRUCT *)lp);
    return TRUE;
  case ROOM_CREATED:
    SetWindowTextW(ui.controls[KEY], app.key);
    return 0;
  case ENABLE_UI:
    if (ui.fullscreen)
      fullscreen(w);
    KillTimer(w, CLOCK_TIMER);
    KillTimer(w, VIDEO_TIMER);
    KillTimer(w, NOTE_TIMER);
    ui.busy = 0;
    update_tray(0);
    layout(w);
    SetFocus(ui.controls[KEY]);
    return 0;
  case STATUS:
    ui.note = (const WCHAR *)lp;
    if (ui.busy)
      SetTimer(w, NOTE_TIMER, 4000, NULL);
    InvalidateRect(w, NULL, FALSE);
    return 0;
  case WM_TIMER:
    if (wp == VIDEO_TIMER) {
      if (app.repaint && IsWindowVisible(w) && InterlockedExchange(&app.repaint, 0))
        InvalidateRect(w, NULL, FALSE);
      return 0;
    }
    if (wp == NOTE_TIMER) {
      KillTimer(w, NOTE_TIMER);
      if (ui.busy && app.online)
        ui.note = L"";
    }
    InvalidateRect(w, NULL, FALSE);
    return 0;
  case REFRESH:
    if (tray_state >= 0)
      update_tray(0);
    if (ui.busy)
      update_controls();
    InvalidateRect(w, NULL, FALSE);
    return 0;
  case WM_ERASEBKGND:
    return 1;
  case WM_PRINTCLIENT:
    paint(w, (HDC)wp);
    return 0;
  case WM_PAINT: {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w, &ps);
    paint(w, dc);
    EndPaint(w, &ps);
    return 0;
  }
  case WM_DESTROY:
    Shell_NotifyIconW(NIM_DELETE, &tray);
    app.leave = 1;
    destroy_view();
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(w, msg, wp, lp);
}
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE prev, LPWSTR cmd, int show) {
  (void)prev;
  (void)cmd;
  int argc;
  WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argc >= 2 && !wcscmp(argv[1], L"--server"))
    return server(argc >= 3 ? _wtoi(argv[2]) : 8080, 0);
  if (argc >= 2 && !wcscmp(argv[1], L"--local")) {
    app.local_port = 8080;
    app.pattern = argc >= 3 && !wcscmp(argv[2], L"--pattern");
  }
  InitializeCriticalSection(&app.lock);
  if (argc >= 2 && !wcscmp(argv[1], L"--probe")) {
    app.probe = 1;
    app.local_port = argc >= 3 ? _wtoi(argv[2]) : 0;
    if (GetEnvironmentVariableW(L"PRIBLIZIT_KEY", app.key, KEY_LEN + 1) != KEY_LEN ||
        wcsspn(app.key, L"0123456789abcdef") != KEY_LEN)
      return 3;
    strcpy(app.name, "Media test");
    app.cam = 1;
  }
  LocalFree(argv);
  /* Local test clients and probes must be able to run side by side. */
  HANDLE startup = NULL;
  if (!app.local_port && !app.probe) {
    startup = CreateMutexW(NULL, FALSE, L"Local\\PriblizitStartup");
    if (startup && WaitForSingleObject(startup, 3000) == WAIT_TIMEOUT) {
      CloseHandle(startup);
      startup = NULL;
    }
    HWND other = NULL;
    while ((other = FindWindowExW(NULL, other, L"Priblizit", NULL))) {
      if (GetPropW(other, L"PriblizitDesktop")) {
        if (startup) {
          ReleaseMutex(startup);
          CloseHandle(startup);
        }
        DWORD pid;
        if (GetWindowThreadProcessId(other, &pid))
          AllowSetForegroundWindow(pid);
        PostMessageW(other, WM_COMMAND, TRAY_SHOW, 0);
        return 0;
      }
    }
  }
  /* Two slots per tile and one work buffer each for capture and decode.
     Swap ownership under the lock instead of copying entire bitmaps. */
  static Frame frames[2 * (SEATS + 1) + 2];
  for (int i = 0; i <= SEATS; i++) {
    app.tiles[i].frame = &frames[i * 2];
    app.tiles[i].shown = &frames[i * 2 + 1];
  }
  app.capture_buffer = &frames[2 * (SEATS + 1)];
  app.decode_buffer = app.capture_buffer + 1;
  init_diagnostics();
  app.frame_ready = CreateEventW(NULL, FALSE, FALSE, NULL);
  app.camera_ready = CreateEventW(NULL, FALSE, FALSE, NULL);
  app.decode_ready = CreateEventW(NULL, FALSE, FALSE, NULL);
  if (!app.frame_ready || !app.camera_ready || !app.decode_ready)
    return 4;
  HANDLE h = CreateThread(NULL, 0, camera_worker, NULL, 0, NULL);
  if (!h)
    return 4;
  CloseHandle(h);
  if (app.probe) {
    network(NULL);
    if (getenv("PRIBLIZIT_REQUIRE_DIRECT") && (app.direct_video < 5 || app.direct_audio < 5))
      return 6;
    return app.got_video >= 5 && app.got_audio >= 5 ? 0 : 5;
  }
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
  WNDCLASSW wc = {0};
  wc.lpfnWndProc = window_proc;
  wc.hInstance = instance;
  wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
  wc.hCursor = LoadCursor(NULL, IDC_ARROW);
  wc.lpszClassName = L"Priblizit";
  if (!RegisterClassW(&wc))
    return 1;
  ui.dpi = GetDpiForSystem();
  HWND w =
      CreateWindowW(wc.lpszClassName, L"Priblizit", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                    CW_USEDEFAULT, CW_USEDEFAULT, px(920), px(640), NULL, NULL, instance, NULL);
  if (!w)
    return 1;
  ShowWindow(w, show);
  InterlockedExchange(&app.hidden, !IsWindowVisible(w));
  if (!app.local_port)
    SetPropW(w, L"PriblizitDesktop", (HANDLE)1);
  if (startup) {
    ReleaseMutex(startup);
    CloseHandle(startup);
  }
  SetFocus(ui.controls[NAME]);
  MSG msg;
  while (GetMessageW(&msg, NULL, 0, 0) > 0) {
    if (ui.busy && msg.message == WM_KEYDOWN) {
      int id = 0;
      if (msg.wParam == VK_F11 || (msg.wParam == VK_ESCAPE && ui.fullscreen))
        id = FULL;
      if (GetKeyState(VK_CONTROL) < 0) {
        if (msg.wParam == 'D')
          id = MIC;
        if (msg.wParam == 'E')
          id = CAM;
      }
      if (id) {
        if (!(msg.lParam & (1L << 30)))
          SendMessageW(w, WM_COMMAND, id, 0);
        continue;
      }
    }
    if (!ui.busy && msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN &&
        msg.hwnd != ui.controls[CREATE_ROOM]) {
      join(w, 0);
      continue;
    }
    if (!IsDialogMessageW(w, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  return 0;
}
