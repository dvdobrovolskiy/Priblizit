#include "client.h"
#include <bcrypt.h>
#include <stdlib.h>

LONGLONG frequency;
static BYTE client_id[ID_BYTES];
static WCHAR path[MAX_PATH];
static volatile LONG writing;
static ULONGLONG previous_cpu;

static ULONGLONG cpu_time(void) {
  FILETIME created, exited, kernel, user;
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
    return 0;
  return (((ULONGLONG)kernel.dwHighDateTime << 32) + kernel.dwLowDateTime +
          ((ULONGLONG)user.dwHighDateTime << 32) + user.dwLowDateTime) /
         10000;
}

void init_diagnostics(void) {
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  frequency = f.QuadPart;
  if (app.probe || getenv("PRIBLIZIT_NO_DIAGNOSTICS"))
    return;
  if (BCryptGenRandom(NULL, client_id, sizeof client_id, BCRYPT_USE_SYSTEM_PREFERRED_RNG))
    return;
  /* Independent local clients simulate separate installations. */
  if (!app.local_port) {
    const WCHAR *key = L"Software\\Priblizit";
    DWORD bytes = sizeof client_id;
    BYTE saved[ID_BYTES];
    if (RegGetValueW(HKEY_CURRENT_USER, key, L"ClientId", RRF_RT_REG_BINARY, NULL, saved, &bytes) ==
            ERROR_SUCCESS &&
        bytes == sizeof saved)
      memcpy(client_id, saved, sizeof saved);
    else
      RegSetKeyValueW(HKEY_CURRENT_USER, key, L"ClientId", REG_BINARY, client_id, sizeof client_id);
  }
  app.diagnostics = 1;
  WCHAR folder[MAX_PATH];
  DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", folder, MAX_PATH);
  if (!n || n >= MAX_PATH - 48)
    return;
  wcscat(folder, L"\\Priblizit");
  CreateDirectoryW(folder, NULL);
  if (app.local_port)
    swprintf(path, MAX_PATH, L"%ls\\test-%lu.log", folder, GetCurrentProcessId());
  else
    swprintf(path, MAX_PATH, L"%ls\\video.log", folder);
}

/* Never block capture, UI or the WebSocket on client disk I/O. At most one
   write can be queued. A slow or full disk only loses a diagnostic sample. */
static DWORD WINAPI write_report(void *arg) {
  char *line = arg;
  FILE *out = _wfopen(path, L"ab");
  if (out) {
    if (!fseek(out, 0, SEEK_END) && ftell(out) > 1024 * 1024 - LOG_LINE) {
      fclose(out);
      out = _wfopen(path, L"wb");
    }
    if (out) {
      fputs(line, out);
      fclose(out);
    }
  }
  free(line);
  InterlockedExchange(&writing, 0);
  return 0;
}

void log_report(long room, int seat, DWORD ms, BYTE *packet) {
  ULONGLONG cpu = cpu_time();
  if (!packet) {
    previous_cpu = cpu;
    for (int i = 0; i < METRIC_COUNT; i++)
      InterlockedExchange(&app.metrics[i], 0);
    return;
  }
  packet[0] = 'D';
  packet[1] = 1;
  memcpy(packet + 2, client_id, sizeof client_id);
  app.metrics[DIRECT_PEERS] = app.direct;
  app.metrics[CPU_MS] = (LONG)(cpu - previous_cpu);
  previous_cpu = cpu;
  app.metrics[ELAPSED_MS] = ms;
  for (int i = 0; i < METRIC_COUNT; i++) {
    LONG value = InterlockedExchange(&app.metrics[i], 0);
    memcpy(packet + 2 + ID_BYTES + 4 * i, &value, 4);
  }
  if (!path[0] || InterlockedExchange(&writing, 1))
    return;
  char *line = malloc(LOG_LINE);
  if (line) {
    format_report(line, room, seat, packet + 1, 0);
    if (QueueUserWorkItem(write_report, line, WT_EXECUTEDEFAULT))
      return;
    free(line);
  }
  InterlockedExchange(&writing, 0);
}
