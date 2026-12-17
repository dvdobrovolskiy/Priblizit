#include "client.h"
#include "direct.h"
#include <stdio.h>
#include <objbase.h>
#include <stdlib.h>

App app;
typedef struct {
  BYTE *data;
  unsigned generation;
  int length, direct;
} Incoming;
typedef struct {
  Incoming inbox[SEATS];
  Direct *direct;
  CRITICAL_SECTION media;
  Audio *players[SEATS];
  DWORD previous[SEATS];
  BYTE *scratch;
  HINTERNET ws;
  volatile LONG done;
  volatile LONG last, ping;
  long room;
  int seat;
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
  Frame *f = app.capture_buffer;
  BYTE *encoded = malloc(MAX_MEDIA);
  if (!im || !f || !encoded) {
    status(L"Video initialization failed");
    goto done;
  }
  int generated = app.probe || app.pattern;
  LONGLONG deadline = 0;
  for (;;) {
    LONG generation = app.epoch;
    if (!app.online || !app.cam) {
      if (camera) {
        close_camera(camera);
        camera = NULL;
      }
      WaitForSingleObject(app.camera_ready, INFINITE);
      continue;
    }
    if (!generated && !camera)
      camera = open_camera();
    if (!generated && !camera) {
      InterlockedExchange(&app.cam, 0);
      InterlockedIncrement(&app.metrics[CAMERA_ERRORS]);
      status(L"Camera unavailable. Check Windows camera access.");
      refresh();
      continue;
    }
    int result = 1;
    if (generated) {
      LONGLONG now = ticks();
      if (deadline < now - frequency / 30)
        deadline = now;
      deadline += frequency / 30;
      Sleep((DWORD)((deadline - now) * 1000 / frequency));
      pattern(f, (int)(GetTickCount() / 20));
    } else
      result = capture(camera, f);
    if (result < 0) {
      close_camera(camera);
      camera = NULL;
      InterlockedExchange(&app.cam, 0);
      InterlockedIncrement(&app.metrics[CAMERA_ERRORS]);
      status(L"Camera stopped. Try enabling it again.");
      refresh();
      continue;
    }
    if (!result) {
      continue;
    }
    LONGLONG begin = ticks();
    int n = encode(im, f, encoded);
    InterlockedIncrement(&app.metrics[CAPTURED]);
    measure(ENCODE_US, begin);
    if (!n) {
      InterlockedExchange(&app.cam, 0);
      InterlockedIncrement(&app.metrics[ENCODE_ERRORS]);
      status(L"Could not encode video");
      refresh();
      continue;
    }
    EnterCriticalSection(&app.lock);
    if (app.online && app.cam && generation == app.epoch) {
      Tile *self = &app.tiles[SEATS];
      Frame *prev = self->frame;
      self->frame = f;
      f = prev;
      if (app.pending)
        InterlockedIncrement(&app.metrics[REPLACED]);
      self->video = self->dirty = 1;
      memcpy(app.jpeg, encoded, n);
      app.pending = n;
    }
    LeaveCriticalSection(&app.lock);
    SetEvent(app.frame_ready);
    InterlockedExchange(&app.repaint, 1);
  }
done:
  app.capture_buffer = f;
  free(encoded);
  release_imaging(im);
  CoUninitialize();
  return 0;
}

/* One WebSocket copy covers every peer that still needs a relay.
   The spare byte ahead of packet holds the masked message type. */
static int send_media(Call *c, BYTE *packet, int length) {
  if (c->direct) {
    unsigned relay = direct_send(c->direct, packet[0], packet + 1, length - 1);
    if (!relay)
      return 1;
    packet[-1] = packet[0] == 'V' ? 'v' : 'a';
    packet[0] = (BYTE)relay;
    packet--;
    length++;
  }
  InterlockedExchangeAdd(&app.metrics[RELAY_TX], length);
  return transmit(c->ws, packet, length);
}

static DWORD WINAPI send_worker(void *arg) {
  Call *c = arg;
  BYTE *storage = malloc(MAX_MEDIA + 2);
  BYTE *packet = storage ? storage + 1 : NULL;
  Audio *input = NULL;
  DWORD heartbeat = GetTickCount(), audio = 0;
  const DWORD started = heartbeat;
  DWORD last_report = started, elapsed;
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
    if (now - heartbeat >= 2000) {
      InterlockedExchange(&c->ping, (LONG)now);
      if (!transmit(c->ws, "H", 1))
        break;
      heartbeat = now;
    }
    if (app.diagnostics && c->room && now - last_report >= 5000) {
      log_report(c->room, c->seat, now - last_report, packet);
      last_report = now;
      if (!transmit(c->ws, packet, REPORT_SIZE + 1))
        break;
    }
    if (app.probe && now - audio >= 40) {
      packet[0] = 'A';
      memset(packet + 1, 37, PCM_BYTES);
      if (!send_media(c, packet, PCM_BYTES + 1))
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
        if (!send_media(c, packet, PCM_BYTES + 1))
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
        LONGLONG begin = ticks();
        packet[0] = 'V';
        if (c->direct && !streaming && !transmit(c->ws, "S", 1))
          break;
        if (!send_media(c, packet, n + 1))
          break;
        measure(SEND_US, begin);
        InterlockedIncrement(&app.metrics[SENT]);
        InterlockedExchangeAdd(&app.metrics[TX_BYTES], n);
        streaming = 1;
      }
    } else if (streaming) {
      if (!transmit(c->ws, "C", 1))
        break;
      streaming = 0;
    }
    WaitForSingleObject(app.frame_ready, app.mic ? 6 : 40);
  }
done:
  elapsed = GetTickCount() - last_report;
  if (packet && app.diagnostics && c->room && elapsed >= 1000) {
    log_report(c->room, c->seat, elapsed, packet);
    if (app.leave && !c->done)
      transmit(c->ws, packet, REPORT_SIZE + 1);
  }
  close_audio(input);
  free(storage);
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
/* Each participant has one waiting JPEG. Rotate through the seats to keep
   a fast sender from monopolizing decode. Swapping pointers keeps socket
   reads and audio independent of both decoding and the GUI. */
static DWORD WINAPI decode_worker(void *arg) {
  Call *c = arg;
  CoInitializeEx(NULL, COINIT_MULTITHREADED);
  Imaging *im = imaging();
  Frame *tmp = app.decode_buffer;
  BYTE *work = c->scratch;
  int next = 0;
  while (!c->done) {
    WaitForSingleObject(app.decode_ready, INFINITE);
    while (!c->done && !app.hidden) {
      EnterCriticalSection(&app.lock);
      int id = next, checked = 0;
      while (checked < SEATS && !c->inbox[id].length) {
        id = (id + 1) % SEATS;
        checked++;
      }
      if (checked == SEATS) {
        LeaveCriticalSection(&app.lock);
        break;
      }
      next = (id + 1) % SEATS;
      Incoming *in = &c->inbox[id];
      int length = in->length, direct = in->direct;
      unsigned generation = in->generation;
      BYTE *prev = work;
      work = in->data;
      in->data = prev;
      in->length = 0;
      LeaveCriticalSection(&app.lock);

      LONGLONG begin = ticks();
      if (!decode(im, work + 2, length, tmp)) {
        InterlockedIncrement(&app.metrics[DECODE_ERRORS]);
        continue;
      }
      InterlockedIncrement(&app.metrics[DECODED]);
      measure(DECODE_US, begin);
      EnterCriticalSection(&app.lock);
      /* A leave, new participant or camera-off cancels in-flight work. */
      if (in->generation == generation) {
        Tile *tile = &app.tiles[id];
        if (app.probe && abs(tmp->bgr[100][302] - 180) < 15) {
          InterlockedIncrement(&app.got_video);
          if (direct)
            InterlockedIncrement(&app.direct_video);
        }
        Frame *old = tile->frame;
        tile->frame = tmp;
        tmp = old;
        tile->video = tile->dirty = 1;
        InterlockedExchange(&app.repaint, 1);
      }
      LeaveCriticalSection(&app.lock);
    }
  }
  app.decode_buffer = tmp;
  release_imaging(im);
  CoUninitialize();
  return 0;
}
static void consume(Call *c, int id, int type, const BYTE *data, int n, int direct) {
  EnterCriticalSection(&c->media);
  if (type == 'A' && n == PCM_BYTES) {
    if (app.probe) {
      if (*data == 37 && data[n - 1] == 37) {
        InterlockedIncrement(&app.got_audio);
        if (direct)
          InterlockedIncrement(&app.direct_audio);
      }
    } else {
      if (!c->players[id])
        c->players[id] = open_audio(0);
      if (!c->players[id])
        status(L"Speaker unavailable");
      play_audio(c->players[id], data);
    }
  } else if (type == 'V' && n > 4 && n <= MAX_MEDIA) {
    DWORD now = GetTickCount();
    if (c->previous[id]) {
      DWORD gap = now - c->previous[id];
      if (gap > (DWORD)app.metrics[MAX_GAP_MS])
        InterlockedExchange(&app.metrics[MAX_GAP_MS], (LONG)gap);
    }
    c->previous[id] = now;
    InterlockedIncrement(&app.metrics[RECEIVED]);
    InterlockedIncrement(&app.metrics[RX_SEAT0 + id]);
    InterlockedExchangeAdd(&app.metrics[RX_BYTES], n);
    EnterCriticalSection(&app.lock);
    Incoming *in = &c->inbox[id];
    if (in->length && !app.hidden)
      InterlockedIncrement(&app.metrics[RX_REPLACED]);
    memcpy(in->data + 2, data, n);
    in->length = n;
    in->direct = direct;
    LeaveCriticalSection(&app.lock);
    if (!app.hidden)
      SetEvent(app.decode_ready);
  }
  LeaveCriticalSection(&c->media);
}

static void udp_media(void *context, int seat, int type, const BYTE *data, int n) {
  consume(context, seat, type, data, n, 1);
}

static void receive(HINTERNET ws, long room, const WCHAR *token) {
  Call call = {.ws = ws, .last = (LONG)GetTickCount(), .room = room};
  InitializeCriticalSection(&call.media);
  HANDLE sender = NULL, decoder = NULL;
  enum { PACKET = MAX_MEDIA + 2 };
  BYTE *pool = malloc((SEATS + 2) * PACKET);
  BYTE *buf = pool;
  DWORD used = 0;
  char hello[NAME_BYTES + 2] = "N";
  strcat(hello, app.name);
  if (!pool || !transmit(ws, hello, (int)strlen(hello)))
    goto done;
  for (int i = 0; i < SEATS; i++)
    call.inbox[i].data = pool + (i + 1) * PACKET;
  call.scratch = pool + (SEATS + 1) * PACKET;
  decoder = CreateThread(NULL, 0, decode_worker, &call, 0, NULL);
  if (!decoder)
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
      call.direct = direct_open(token, id, udp_media, &call);
      EnterCriticalSection(&app.lock);
      call.seat = id;
      log_report(room, id, 0, NULL);
      from_utf8(app.room, 96, data, n);
      app.pending = 0;
      InterlockedIncrement(&app.epoch);
      InterlockedExchange(&app.online, 1);
      LeaveCriticalSection(&app.lock);
      SetEvent(app.camera_ready);
      sender = CreateThread(NULL, 0, send_worker, &call, 0, NULL);
      if (!sender)
        break;
      status(L"Connected");
      refresh();
      continue;
    }
    if (!sender)
      break;
    if (type == 'H') {
      InterlockedExchange(&app.metrics[RTT_MS], (LONG)(GetTickCount() - (DWORD)call.ping));
      continue;
    }
    if (type == 'A' || type == 'V') {
      consume(&call, id, type, data, n, 0);
      continue;
    }
    direct_signal(call.direct, id, type, data, n);
    if (type == 'P' || type == 'S')
      continue;
    if (type != 'N' && type != 'L' && type != 'C')
      continue;
    EnterCriticalSection(&call.media);
    if (type == 'L') {
      close_audio(call.players[id]);
      call.players[id] = NULL;
    }
    call.previous[id] = 0;
    EnterCriticalSection(&app.lock);
    if (type == 'N')
      from_utf8(tile->name, NAME_BYTES + 1, data, n);
    if (type == 'L')
      tile->name[0] = 0;
    tile->video = 0;
    call.inbox[id].length = 0;
    call.inbox[id].generation++;
    LeaveCriticalSection(&app.lock);
    LeaveCriticalSection(&call.media);
    refresh();
  }
done:
  InterlockedExchange(&call.done, 1);
  InterlockedExchange(&app.online, 0);
  InterlockedIncrement(&app.epoch);
  SetEvent(app.frame_ready);
  SetEvent(app.decode_ready);
  if (decoder) {
    WaitForSingleObject(decoder, INFINITE);
    CloseHandle(decoder);
  }
  if (sender) {
    WaitForSingleObject(sender, INFINITE);
    CloseHandle(sender);
  }
  direct_close(call.direct);
  DeleteCriticalSection(&call.media);
  for (int i = 0; i < SEATS; i++)
    close_audio(call.players[i]);
  free(pool);
  EnterCriticalSection(&app.lock);
  for (int i = 0; i <= SEATS; i++) {
    app.tiles[i].name[0] = 0;
    app.tiles[i].video = app.tiles[i].dirty = 0;
  }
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
  session = WinHttpOpen(L"Priblizit/0.6", WINHTTP_ACCESS_TYPE_NO_PROXY, NULL, NULL, 0);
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
  int allow_direct = !getenv("PRIBLIZIT_RELAY_ONLY");
  swprintf(auth, 96, L"Authorization: Bearer %ls\r\n%ls", app.key,
           allow_direct ? L"X-Priblizit-P2P: 1\r\n" : L"");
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
  /* Older relays reject unknown messages. Only send D1 when advertised. */
  WCHAR header[32];
  len = sizeof header;
  long room = 0;
  if (app.diagnostics &&
      WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"X-Priblizit-Stats-V1", header, &len,
                          NULL) &&
      _wtol(header) > 0)
    room = _wtol(header);
  WCHAR token[KEY_LEN + 1] = {0};
  len = sizeof token;
  if (!allow_direct ||
      !WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"X-Priblizit-P2P", token, &len, NULL) ||
      len != KEY_LEN * sizeof(WCHAR))
    token[0] = 0;
  ws = WinHttpWebSocketCompleteUpgrade(request, 0);
  if (!ws) {
    code = 0;
    goto done;
  }
  WinHttpCloseHandle(request);
  request = NULL;
  if (!app.leave)
    receive(ws, room, token);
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
