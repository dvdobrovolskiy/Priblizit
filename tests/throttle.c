/* Deterministic sliding-window checks without sleeps or network traffic. */
#include "../src/registration.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
  time_t now = 10000;
  for (int batch = 0; batch < 6; batch++) {
    for (int i = 0; i < 5; i++)
      assert(throttle_registration("A", now) == 0);
    if (batch < 5)
      assert(throttle_registration("A", now + 59) == 1);
    now += 60;
  }
  assert(throttle_registration("A", now) == 3240);
  assert(throttle_registration("B", now) == 0);
  assert(throttle_registration("A", 13600) == 0);
  now = 20000;
  for (int i = 0; i < 60; i++) {
    char ip[16];
    snprintf(ip, sizeof ip, "192.0.2.%d", i);
    assert(throttle_registration(ip, now) == 0);
  }
  assert(throttle_registration("new", now + 25) == 35);
  assert(throttle_registration("new", now + 60) == 0);
  puts("Per-client and global throttle windows passed");
}
