#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "registration.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <io.h>
#include <share.h>
#else
#include <openssl/sha.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#define SESSION_LIFETIME (30 * 24 * 3600)
static FILE *db, *room_ids;
static long count;
static int hash_secret(const char *secret, unsigned char *out) {
#ifdef _WIN32
  BCRYPT_ALG_HANDLE alg;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0))
    return 0;
  int ok = !BCryptHash(alg, NULL, 0, (PUCHAR)secret, KEY_LEN, out, 32);
  BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
#else
  return SHA256((const unsigned char *)secret, KEY_LEN, out) != NULL;
#endif
}

int registrations_open(void) {
  const char *path = getenv("PRIBLIZIT_REGISTRATIONS");
  if (!path || !*path)
    path = "registrations.dat";
#ifndef _WIN32
  umask(0077);
#endif
  char sequence[4096];
  if (strlen(path) + sizeof(".rooms") > sizeof sequence)
    return 0;
  snprintf(sequence, sizeof sequence, "%s.rooms", path);
#ifdef _WIN32
  room_ids = _fsopen(sequence, "ab", _SH_DENYRW);
#else
  room_ids = fopen(sequence, "ab");
  if (room_ids && flock(fileno(room_ids), LOCK_EX | LOCK_NB) != 0)
    return 0;
#endif
  if (!room_ids)
    return 0;
  FILE *create = fopen(path, "ab");
  if (!create)
    return 0;
  fclose(create);
  db = fopen(path, "r+b");
  if (!db || fseek(db, 0, SEEK_END))
    return 0;
  long size = ftell(db);
  if (size < 0 || size % sizeof(Registration))
    return 0;
  count = size / (long)sizeof(Registration);
  return 1;
}
/* A single writer appends one byte per number. Commit before publishing:
   a crash can skip a number but never rolls back a successfully issued ID. */
long allocate_room_id(void) {
  if (fseek(room_ids, 0, SEEK_END))
    return 0;
  long offset = ftell(room_ids);
  if (offset < 0 || offset > LONG_MAX - 100001 || fputc('.', room_ids) == EOF || fflush(room_ids))
    return 0;
#ifdef _WIN32
  if (_commit(_fileno(room_ids)))
    return 0;
#else
  if (fsync(fileno(room_ids)))
    return 0;
#endif
  return offset + 100001;
}
int issued_room_id(long id) {
  return id >= 100001 && !fseek(room_ids, 0, SEEK_END) && ftell(room_ids) > id - 100001;
}
long registration_count(void) { return count; }
int registration_read(long id, Registration *record) {
  if (id < 1 || id > count)
    return 0;
  if (fseek(db, (id - 1) * (long)sizeof *record, SEEK_SET) ||
      fread(record, sizeof *record, 1, db) != 1)
    return 0;
  return !record->created[20] && !record->name[NAME_BYTES];
}
static int store(long id, const Registration *record) {
  if (id <= 0 || id > LONG_MAX / (long)sizeof *record)
    return 0;
  clearerr(db);
  if (fseek(db, (id - 1) * (long)sizeof *record, SEEK_SET) ||
      fwrite(record, sizeof *record, 1, db) != 1 || fflush(db))
    return 0;
#ifdef _WIN32
  return !_commit(_fileno(db));
#else
  return !fsync(fileno(db));
#endif
}
int register_member(Member *user, const char *secret) {
  if (!hash_secret(secret, user->record.hash))
    return 0;
  snprintf(user->record.created, sizeof user->record.created, "%lld", (long long)time(NULL));
  if (!store(count + 1, &user->record))
    return 0;
  user->id = ++count;
  return 1;
}
int identify_member(Member *user, const char *cookie) {
  size_t len = strspn(cookie, "0123456789");
  if (!len || len > 9 || cookie[len] != '.')
    return 0;
  const char *secret = cookie + len + 1;
  if (strlen(secret) != KEY_LEN || strspn(secret, "0123456789abcdef") != KEY_LEN)
    return 0;
  long id = strtol(cookie, NULL, 10);
  unsigned char hash[32];
  if (!registration_read(id, &user->record) ||
      atoll(user->record.created) + SESSION_LIFETIME <= (long long)time(NULL) ||
      !hash_secret(secret, hash))
    return 0;
  volatile unsigned diff = 0;
  for (int i = 0; i < 32; i++)
    diff |= hash[i] ^ user->record.hash[i];
  if (diff)
    return 0;
  /* Never put the actual browser credential in a form. */
  for (int i = 0; i < KEY_LEN / 2; i++)
    sprintf(user->csrf + 2 * i, "%02x", hash[i]);
  user->id = id;
  return 1;
}
int sign_out_member(long id) {
  Registration row;
  if (!registration_read(id, &row))
    return 0;
  memset(row.hash, 0, sizeof row.hash);
  return store(id, &row);
}

/* Trim Unicode whitespace and reject malformed UTF-8, controls, bidi
   overrides and names that contain only invisible spacing. */
static int space(unsigned c) {
  return c == 32 || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200d) || c == 0x2028 ||
         c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000 || c == 0xfeff;
}
int clean_name(char *name) {
  unsigned char *p = (unsigned char *)name, *start = NULL, *end = NULL;
  while (*p) {
    unsigned char *first = p;
    unsigned cp = *p++;
    if (cp >= 128) {
      if (cp < 194 || cp > 244)
        return 0;
      int n = cp < 224 ? 1 : cp < 240 ? 2 : 3;
      unsigned min_value = n == 1 ? 128 : n == 2 ? 2048 : 65536;
      cp &= 0x7f >> (n + 1);
      while (n--) {
        if ((*p & 0xc0) != 0x80)
          return 0;
        cp = (cp << 6) | (*p++ & 63);
      }
      if (cp < min_value || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
        return 0;
    }
    if (cp < 32 || (cp >= 127 && cp <= 159) || (cp >= 0x202a && cp <= 0x202e) ||
        (cp >= 0x2066 && cp <= 0x2069))
      return 0;
    if (!space(cp)) {
      if (!start)
        start = first;
      end = p;
    }
  }
  if (!start || end - start > NAME_BYTES)
    return 0;
  size_t n = (size_t)(end - start);
  memmove(name, start, n);
  name[n] = 0;
  return 1;
}

/* Sliding windows. The global minute budget bounds the number of active
   addresses in any hour to 3600. Never evict a live address to admit a new one. */
enum { PER_MINUTE = 5, PER_HOUR = 30, GLOBAL_MINUTE = 60, ADDRESS_SLOTS = GLOBAL_MINUTE * 60 };
typedef struct {
  char address[48];
  time_t attempts[PER_HOUR];
} Limit;
typedef struct {
  Limit limits[ADDRESS_SLOTS];
  time_t global[GLOBAL_MINUTE];
} Throttle;
static Throttle signup_limits, room_limits;
static int wait_seconds(time_t last, int interval, time_t now) {
  if (!last || now - last >= interval)
    return 0;
  return last > now ? interval : (int)(last + interval - now);
}
static void remember(time_t *times, int n, time_t now) {
  memmove(times + 1, times, (n - 1) * sizeof *times);
  times[0] = now;
}
static int throttle(Throttle *bucket, const char *source, time_t now) {
  Limit *limits = bucket->limits;
  time_t *global = bucket->global;
  int retry = wait_seconds(global[GLOBAL_MINUTE - 1], 60, now);
  if (retry)
    return retry;
  Limit *slot = NULL;
  for (int i = 0; i < ADDRESS_SLOTS; i++) {
    Limit *current = &limits[i];
    if (!strcmp(current->address, source)) {
      slot = current;
      break;
    }
    if (!slot && !wait_seconds(current->attempts[0], 3600, now))
      slot = current;
  }
  if (!slot || !*source || strlen(source) >= sizeof slot->address)
    return 60;
  if (strcmp(slot->address, source)) {
    memset(slot, 0, sizeof *slot);
    strcpy(slot->address, source);
  }
  int minute = wait_seconds(slot->attempts[PER_MINUTE - 1], 60, now);
  int hour = wait_seconds(slot->attempts[PER_HOUR - 1], 3600, now);
  if (minute || hour)
    return minute > hour ? minute : hour;
  remember(slot->attempts, PER_HOUR, now);
  remember(global, GLOBAL_MINUTE, now);
  return 0;
}
int throttle_registration(const char *source, time_t now) {
  return throttle(&signup_limits, source, now);
}
int throttle_rooms(const char *source, time_t now) { return throttle(&room_limits, source, now); }
