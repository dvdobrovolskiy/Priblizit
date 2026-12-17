#include "client.h"
#include <stdio.h>
#include <objbase.h>
#include <stdlib.h>

App app;
typedef struct {
  HINTERNET ws;
  volatile LONG done;
  volatile LONG last;
} Call;
void refresh(void) {
  if (app.window)
    PostMessageW(app.window, REFRESH, 0, 0);
}
void status(const WCHAR *text) {
  if (app.window)
    PostMessageW(app.window, STATUS, 0, (LPARAM)text);
}
static int transmit(HINTERNET ws, const void *data, int n) {
  return WinHttpWebSocketSend(ws, WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE, (void *)data, n) ==
         0;
}

static void pattern(Frame *f, int step) {
  for (int y = 0; y < HEIGHT; y++)
    for (int x = 0; x < WIDTH; x++) {
      BYTE *b = &f->bgr[y][x * 3];
      b[0] = (BYTE)(x + step);
      b[1] = (BYTE)y;
      b[2] = 180;
    }
}
DWORD WINAPI camera_worker(void *arg) {
  (void)arg;
  CoInitializeEx(NULL, COINIT_MULTITHREADED);
  Imaging *im = imaging();
  Camera *camera = NULL;
  Frame *f = malloc(sizeof *f);
  BYTE *encoded = malloc(MAX_MEDIA);
  if (!im || !f || !encoded) {
    status(L"Video initialization failed");
    goto done;
  }
  for (;;) {
    LONG generation = app.epoch;
    if (!app.online || !app.cam) {
      if (camera) {
        close_camera(camera);
        camera = NULL;
      }
      Sleep(80);
      continue;
    }
    if (!app.probe && !camera)
      camera = open_camera();
    if (!app.probe && !camera) {
      InterlockedExchange(&app.cam, 0);
      status(L"Camera unavailable. Check Windows camera access.");
      refresh();
      continue;
    }
    int result = 1;
    if (app.probe) {
      Sleep(85);
      pattern(f, (int)(GetTickCount() / 20));
    } else
      result = capture(camera, f);
    if (result < 0) {
      close_camera(camera);
      camera = NULL;
      InterlockedExchange(&app.cam, 0);
      status(L"Camera stopped. Try enabling it again.");
      refresh();
      continue;
    }
    if (!result) {
      Sleep(5);
      continue;
    }
    int n = encode(im, f, encoded);
    if (!n) {
      InterlockedExchange(&app.cam, 0);
      status(L"Could not encode video");
      refresh();
      continue;
    }
    EnterCriticalSection(&app.lock);
    if (app.online && app.cam && generation == app.epoch) {
      app.tiles[SEATS].frame = *f;
      app.tiles[SEATS].video = 1;
      memcpy(app.jpeg, encoded, n);
      app.pending = n;
    }
    LeaveCriticalSection(&app.lock);
    refresh();
  }
done:
  free(f);
  free(encoded);
  release_imaging(im);
  CoUninitialize();
  return 0;
}

static DWORD WINAPI send_worker(void *arg) {
  Call *c = arg;
  BYTE *packet = malloc(MAX_MEDIA + 1);
  Audio *input = NULL;
  DWORD heartbeat = GetTickCount(), audio = 0;
  const DWORD started = heartbeat;
  int streaming = 0;
  if (!packet)
    goto done;
  while (!app.leave && !c->done) {
    DWORD now = GetTickCount();
    /* Probes run for the same interval on both sides. Stopping as soon as
       one receiver hit its frame quota could strand a slower peer. */
    if (app.probe && now - started >= 3000)
      break;
    if (now - (DWORD)c->last > 17000)
      break;
    if (now - heartbeat >= 5000) {
      if (!transmit(c->ws, "H", 1))
        break;
      heartbeat = now;
    }
    if (app.probe && now - audio >= 40) {
      packet[0] = 'A';
      memset(packet + 1, 37, PCM_BYTES);
      if (!transmit(c->ws, packet, PCM_BYTES + 1))
        break;
      audio = now;
    }
    if (app.mic && !app.probe) {
      if (!input)
        input = open_audio(1);
      if (!input) {
        InterlockedExchange(&app.mic, 0);
        status(L"Microphone unavailable. Check Windows privacy settings.");
        refresh();
      } else if (record_audio(input, packet + 1) && app.mic) {
        packet[0] = 'A';
        if (!transmit(c->ws, packet, PCM_BYTES + 1))
          break;
      }
    } else if (input) {
      close_audio(input);
      input = NULL;
    }
    if (app.cam) {
      EnterCriticalSection(&app.lock);
      int n = app.pending;
      app.pending = 0;
      if (n)
        memcpy(packet + 1, app.jpeg, n);
      LeaveCriticalSection(&app.lock);
      if (n && app.cam) {
        packet[0] = 'V';
        if (!transmit(c->ws, packet, n + 1))
          break;
        streaming = 1;
      }
    } else if (streaming) {
      if (!transmit(c->ws, "C", 1))
        break;
      streaming = 0;
    }
    Sleep(app.mic || app.cam ? 6 : 40);
  }
done:
  close_audio(input);
  free(packet);
  if (!InterlockedExchange(&c->done, 1))
    WinHttpWebSocketShutdown(c->ws, 1000, NULL, 0);
  return 0;
}
static void from_utf8(WCHAR *out, int cap, BYTE *data, int n) {
  int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (char *)data, n, out, cap - 1);
  out[count] = 0;
  if (!count)
    wcscpy(out, L"Guest");
}
static void receive(HINTERNET ws) {
  Call call = {ws, 0, (LONG)GetTickCount()};
  HANDLE sender = NULL;
  Audio *players[SEATS] = {0};
  Imaging *im = imaging();
  Frame *tmp = malloc(sizeof *tmp);
  BYTE *buf = malloc(MAX_MEDIA + 2);
  DWORD used = 0;
  char hello[NAME_BYTES + 2] = "N";
  strcat(hello, app.name);
  if (!tmp || !buf || !im || !transmit(ws, hello, (int)strlen(hello)))
    goto done;
  while (!call.done && !app.leave) {
    DWORD got = 0;
    WINHTTP_WEB_SOCKET_BUFFER_TYPE kind;
    if (WinHttpWebSocketReceive(ws, buf + used, MAX_MEDIA + 2 - used, &got, &kind))
      break;
    used += got;
    if (kind == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE && used < MAX_MEDIA + 2)
      continue;
    if (kind != WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE || used < 2 || buf[1] >= SEATS)
      break;
    int type = buf[0], id = buf[1], n = (int)used - 2;
    used = 0;
    InterlockedExchange(&call.last, (LONG)GetTickCount());
    BYTE *data = buf + 2;
    Tile *tile = &app.tiles[id];
    if (type == 'W' && !sender) {
      EnterCriticalSection(&app.lock);
      from_utf8(app.room, 96, data, n);
      app.pending = 0;
      InterlockedIncrement(&app.epoch);
      InterlockedExchange(&app.online, 1);
      LeaveCriticalSection(&app.lock);
      sender = CreateThread(NULL, 0, send_worker, &call, 0, NULL);
      if (!sender)
        break;
      status(L"Connected");
      refresh();
      continue;
    }
    if (!sender)
      break;
    if (type == 'H')
      continue;
    if (type == 'A' && n == PCM_BYTES) {
      if (app.probe) {
        if (*data == 37 && data[n - 1] == 37)
          InterlockedIncrement(&app.got_audio);
      } else {
        if (!players[id])
          players[id] = open_audio(0);
        if (!players[id])
          status(L"Speaker unavailable");
        play_audio(players[id], data);
      }
      continue;
    }
    if (type == 'L') {
      close_audio(players[id]);
      players[id] = NULL;
    }
    if (type == 'V' && !decode(im, data, n, tmp))
      continue;
    EnterCriticalSection(&app.lock);
    if (type == 'N') {
      from_utf8(tile->name, NAME_BYTES + 1, data, n);
      tile->video = 0;
    }
    if (type == 'L') {
      tile->name[0] = 0;
      tile->video = 0;
    }
    if (type == 'C')
      tile->video = 0;
    if (type == 'V') {
      tile->frame = *tmp;
      tile->video = 1;
      if (app.probe && abs(tmp->bgr[100][302] - 180) < 15)
        InterlockedIncrement(&app.got_video);
    }
    LeaveCriticalSection(&app.lock);
    refresh();
  }
done:
  InterlockedExchange(&call.done, 1);
  InterlockedExchange(&app.online, 0);
  InterlockedIncrement(&app.epoch);
  if (sender) {
    WaitForSingleObject(sender, INFINITE);
    CloseHandle(sender);
  }
  for (int i = 0; i < SEATS; i++)
    close_audio(players[i]);
  free(buf);
  free(tmp);
  release_imaging(im);
  EnterCriticalSection(&app.lock);
  memset(app.tiles, 0, sizeof app.tiles);
  app.room[0] = 0;
  app.pending = 0;
  LeaveCriticalSection(&app.lock);
  refresh();
}

/* This POST is issued just once. Reconnects use the returned key, so a
   transient WebSocket failure never creates additional rooms. */
static DWORD create_instant_room(HINTERNET host) {
  DWORD code = 0, len = sizeof code, flags = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
  HINTERNET req = WinHttpOpenRequest(host, L"POST", L"/api/rooms", NULL, NULL, NULL,
                                     app.local_port ? 0 : WINHTTP_FLAG_SECURE);
  if (!req)
    return 0;
  if (!WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &flags, sizeof flags) ||
      !WinHttpSendRequest(req, L"X-Priblizit-Create: 1\r\n", (DWORD)-1, NULL, 0, 0, 0) ||
      !WinHttpReceiveResponse(req, NULL) ||
      !WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code,
                           &len, NULL) ||
      code != 201)
    goto done;
  char key[KEY_LEN + 1] = {0};
  DWORD used = 0, got;
  while (used < KEY_LEN) {
    if (!WinHttpReadData(req, key + used, KEY_LEN - used, &got) || !got)
      break;
    used += got;
  }
  if (used != KEY_LEN || strspn(key, "0123456789abcdef") != KEY_LEN) {
    code = 0;
    goto done;
  }
  for (int i = 0; i < KEY_LEN; i++)
    app.key[i] = (WCHAR)key[i];
  app.key[KEY_LEN] = 0;
  if (app.window)
    PostMessageW(app.window, ROOM_CREATED, 0, 0);
done:
  WinHttpCloseHandle(req);
  return code;
}

static DWORD connect_call(void) {
  HINTERNET session = NULL, host = NULL, request = NULL, ws = NULL;
  DWORD code = 0, len = sizeof code;
  WCHAR auth[96];
  session = WinHttpOpen(L"Priblizit/0.4", WINHTTP_ACCESS_TYPE_NO_PROXY, NULL, NULL, 0);
  if (!session)
    goto done;
  WinHttpSetTimeouts(session, 5000, 6000, 6000, 20000);
  host = WinHttpConnect(session, app.local_port ? L"127.0.0.1" : L"" ENDPOINT,
                        app.local_port ? (INTERNET_PORT)app.local_port : 443, 0);
  if (!host)
    goto done;
  if (!app.key[0]) {
    code = create_instant_room(host);
    if (code != 201 || app.leave)
      goto done;
    code = 0;
  }
  swprintf(auth, 96, L"Authorization: Bearer %ls\r\n", app.key);
  request = WinHttpOpenRequest(host, L"GET", L"/call", NULL, NULL, NULL,
                               app.local_port ? 0 : WINHTTP_FLAG_SECURE);
  if (!request)
    goto done;
  DWORD flags = WINHTTP_DISABLE_REDIRECTS;
  if (!WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &flags, sizeof flags) ||
      !WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0) ||
      !WinHttpSendRequest(request, auth, (DWORD)-1, NULL, 0, 0, 0) ||
      !WinHttpReceiveResponse(request, NULL) ||
      !WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL,
                           &code, &len, NULL) ||
      code != 101)
    goto done;
  ws = WinHttpWebSocketCompleteUpgrade(request, 0);
  if (!ws) {
    code = 0;
    goto done;
  }
  WinHttpCloseHandle(request);
  request = NULL;
  if (!app.leave)
    receive(ws);
done:
  if (ws)
    WinHttpCloseHandle(ws);
  if (request)
    WinHttpCloseHandle(request);
  if (host)
    WinHttpCloseHandle(host);
  if (session)
    WinHttpCloseHandle(session);
  return code;
}
DWORD WINAPI network(void *arg) {
  (void)arg;
  CoInitializeEx(NULL, COINIT_MULTITHREADED);
  const WCHAR *reason = L"Could not connect. Check your connection and try again.";
  for (int i = 0; i < 5 && !app.leave; i++) {
    DWORD start = GetTickCount();
    DWORD code = connect_call();
    if (app.probe)
      break;
    if (!app.key[0]) {
      reason = code == 429   ? L"Too many rooms created. Please try again later."
               : code == 409 ? L"All instant rooms are busy. Try again shortly."
                             : L"Could not create a room. Please try again.";
      break;
    }
    if (code == 403 || code == 401) {
      reason = L"Invalid or expired session key.";
      break;
    }
    if (code == 409) {
      reason = L"Room full. Up to four people can join.";
      break;
    }
    if (app.leave)
      break;
    if (GetTickCount() - start > 30000)
      i = 0;
    if (i < 4) {
      status(L"Connection lost. Reconnecting...");
      for (int t = 0; t < (10 << i) && !app.leave; t++)
        Sleep(50);
    }
  }
  if (!app.probe) {
    status(app.leave ? L"Call ended" : reason);
    PostMessageW(app.window, ENABLE_UI, 0, 0);
  }
  CoUninitialize();
  return 0;
}
