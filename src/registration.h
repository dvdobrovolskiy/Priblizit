#pragma once
#include "protocol.h"
#include <time.h>

/* Fixed-size records allow direct lookups by registration number without
   loading the whole list. Only a hash of the browser secret goes to disk. */
typedef struct {
  char created[21], name[NAME_BYTES + 1];
  unsigned char hash[32];
} Registration;
typedef struct {
  long id;
  char csrf[KEY_LEN + 1];
  Registration record;
} Member;

int registrations_open(void);
long registration_count(void);
int registration_read(long id, Registration *record);
int register_member(Member *user, const char *secret);
int identify_member(Member *user, const char *cookie);
int sign_out_member(long id);
int clean_name(char *name);
int throttle_registration(const char *source, time_t now);
long allocate_room_id(void);
int issued_room_id(long id);
int throttle_rooms(const char *source, time_t now);
