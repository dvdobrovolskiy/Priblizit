#pragma once
#include <stdint.h>
#include <stdio.h>
#include <time.h>

/* D1 is a fixed binary record. The relay supplies the room and seat.
   All counters are unsigned little-endian 32-bit values per interval. */
enum {
  ELAPSED_MS,
  CAPTURED,
  SENT,
  RECEIVED,
  PAINTS,
  REPLACED,
  ENCODE_US,
  DECODE_US,
  SEND_US,
  PAINT_US,
  TX_BYTES,
  RX_BYTES,
  RTT_MS,
  MAX_GAP_MS,
  CAMERA_ERRORS,
  ENCODE_ERRORS,
  DECODE_ERRORS,
  CPU_MS,
  RX_SEAT0,
  RX_SEAT1,
  RX_SEAT2,
  RX_SEAT3,
  DECODED,
  RX_REPLACED,
  DIRECT_TX,
  DIRECT_RX,
  RELAY_TX,
  DIRECT_PEERS,
  METRIC_COUNT
};
enum { ID_BYTES = 16, REPORT_SIZE = 1 + ID_BYTES + 4 * METRIC_COUNT, LOG_LINE = 768 };

static inline void format_report(char line[LOG_LINE], long room, int seat,
                                 const unsigned char *report, unsigned relay_drops) {
  unsigned v[METRIC_COUNT];
  char client[ID_BYTES * 2 + 1], utc[32] = "unknown";
  for (int i = 0; i < ID_BYTES; i++)
    sprintf(client + 2 * i, "%02x", report[1 + i]);
  for (int i = 0; i < METRIC_COUNT; i++) {
    const unsigned char *p = report + 1 + ID_BYTES + i * 4;
    v[i] = p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24;
  }
  time_t now = time(NULL);
  struct tm *stamp = gmtime(&now);
  if (stamp)
    strftime(utc, sizeof utc, "%Y-%m-%dT%H:%M:%SZ", stamp);
  double rate = 1000.0 / (v[ELAPSED_MS] ? v[ELAPSED_MS] : 1);
  snprintf(line, LOG_LINE,
           "%s room=%ld seat=%d client=%s ms=%u capture_fps=%.1f send_fps=%.1f "
           "receive_fps=%.1f paint_fps=%.1f rx_frames=%u,%u,%u,%u replaced=%u relay_drops=%u "
           "up_kbps=%.0f down_kbps=%.0f rtt_ms=%u max_gap_ms=%u cpu_ms=%u "
           "encode_us=%u decode_us=%u send_us=%u paint_us=%u camera_errors=%u "
           "encode_errors=%u decode_errors=%u decoded=%u rx_replaced=%u direct_tx=%u direct_rx=%u "
           "relay_tx=%u direct_peers=%u\n",
           utc, room, seat, client, v[ELAPSED_MS], v[CAPTURED] * rate, v[SENT] * rate,
           v[RECEIVED] * rate, v[PAINTS] * rate, v[RX_SEAT0], v[RX_SEAT1], v[RX_SEAT2], v[RX_SEAT3],
           v[REPLACED], relay_drops, v[TX_BYTES] * rate * .008, v[RX_BYTES] * rate * .008,
           v[RTT_MS], v[MAX_GAP_MS], v[CPU_MS], v[ENCODE_US] / (v[CAPTURED] ? v[CAPTURED] : 1),
           v[DECODE_US] / (v[DECODED] ? v[DECODED] : 1), v[SEND_US] / (v[SENT] ? v[SENT] : 1),
           v[PAINT_US] / (v[PAINTS] ? v[PAINTS] : 1), v[CAMERA_ERRORS], v[ENCODE_ERRORS],
           v[DECODE_ERRORS], v[DECODED], v[RX_REPLACED], v[DIRECT_TX], v[DIRECT_RX], v[RELAY_TX],
           v[DIRECT_PEERS]);
}
