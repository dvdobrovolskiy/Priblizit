#pragma once
#include "client.h"

typedef struct Direct Direct;
typedef void (*ReceiveMedia)(void *call, int seat, int type, const BYTE *data, int n);
Direct *direct_open(const WCHAR *token, int seat, ReceiveMedia deliver, void *call);
void direct_close(Direct *d);
void direct_signal(Direct *d, int seat, int type, const BYTE *data, int n);
/* Return the seat mask still requiring a WebSocket copy. */
unsigned direct_send(Direct *d, int type, const BYTE *data, int n);
