#include "client.h"
#include <shellapi.h>
#include <stdlib.h>
#include <stdio.h>
#include <wchar.h>

#include "ui.h"
enum { CLOCK_TIMER = 1, NOTE_TIMER };
static void join(HWND w) {
  WCHAR name[65], key[80];
  GetWindowTextW(ui.controls[NAME], name, 65);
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
  if (n != KEY_LEN) {
    status(L"Paste the 32-character session key from your host.");
    return;
  }
  if (!name[wcsspn(name, L" ")] ||
      !WideCharToMultiByte(CP_UTF8, 0, name, -1, app.name, sizeof app.name, NULL, NULL)) {
    status(L"Enter a short display name.");
    return;
  }
  ui.busy = 1;
  ui.started = 0;
  SetTimer(w, CLOCK_TIMER, 1000, NULL);
  app.leave = 0;
  app.mic = 0;
  app.cam = 0;
  ui.note = L"Connecting...";
  layout(w);
  SetFocus(ui.controls[FIT]);
  HANDLE h = CreateThread(NULL, 0, network, NULL, 0, NULL);
  if (h)
    CloseHandle(h);
  else {
    KillTimer(w, CLOCK_TIMER);
    ui.busy = 0;
    ui.note = L"Unable to start connection";
    layout(w);
  }
}
static LRESULT CALLBACK window_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
  case WM_CREATE:
    app.window = w;
    setup_view(w);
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
    case JOIN:
      if (!ui.busy)
        join(w);
      break;
    case ADMIN:
      ShellExecuteW(w, L"open",
                    app.local_port ? L"http://127.0.0.1:8080/register" : L"https://" ENDPOINT "/register",
                    NULL, NULL, SW_SHOWNORMAL);
      break;
    case FIT:
      ui.fit = !ui.fit;
      break;
    case FULL:
      fullscreen(w);
      break;
    case LEAVE:
      InterlockedExchange(&app.leave, 1);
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
        EnterCriticalSection(&app.lock);
        InterlockedIncrement(&app.epoch);
        app.cam = !app.cam;
        app.tiles[SEATS].video = 0;
        app.pending = 0;
        LeaveCriticalSection(&app.lock);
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
  case ENABLE_UI:
    if (ui.fullscreen)
      fullscreen(w);
    KillTimer(w, CLOCK_TIMER);
    KillTimer(w, NOTE_TIMER);
    ui.busy = 0;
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
    if (wp == NOTE_TIMER) {
      KillTimer(w, NOTE_TIMER);
      if (ui.busy && app.online)
        ui.note = L"";
    }
    InvalidateRect(w, NULL, FALSE);
    return 0;
  case REFRESH:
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
  if (argc >= 2 && !wcscmp(argv[1], L"--local"))
    app.local_port = 8080;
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
  HANDLE h = CreateThread(NULL, 0, camera_worker, NULL, 0, NULL);
  if (!h)
    return 4;
  CloseHandle(h);
  if (app.probe) {
    network(NULL);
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
        msg.hwnd != ui.controls[ADMIN]) {
      join(w);
      continue;
    }
    if (!IsDialogMessageW(w, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  return 0;
}
