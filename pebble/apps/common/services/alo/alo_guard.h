/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

//! What the sensors make up by themselves. No hardware and no clock in here.

//! Water on the glass makes touches that jump about. A finger does not.
struct alo_wet_glass {
  bool down;
  bool has_step;
  int16_t x;
  int16_t y;
  int16_t step_x;
  int16_t step_y;
  uint64_t moved_ms;
  uint64_t lifted_ms;
  uint64_t jumps_ms[4];
  uint8_t next;
  uint8_t num_jumps;
  uint64_t dry_at_ms;
};

//! Follows a touch. @param now_ms Uptime.
void alo_wet_glass_touch(struct alo_wet_glass *w, bool down, int16_t x, int16_t y, uint64_t now_ms);
//! Whether gestures on the glass mean nothing now.
bool alo_wet_glass_is_wet(const struct alo_wet_glass *w, uint64_t now_ms);

//! The phone stays behind while its owner walks away.
struct alo_left_phone {
  bool lost;
  uint64_t lost_ms;
  uint32_t walked_ms;
};

//! The connection was lost, with a wrist in the watch.
void alo_left_phone_lost(struct alo_left_phone *l, uint64_t now_ms);
void alo_left_phone_found(struct alo_left_phone *l);
//! Follows the walk. @return true once, when the wearer should be told.
bool alo_left_phone_follow(struct alo_left_phone *l, bool walking, uint32_t elapsed_ms,
                           uint64_t now_ms);

//! A palm that covers the screen on purpose lies there for a second and lifts. A sleeve and a
//! pillow stay.
#define ALO_PALM_MIN_MS 1000
#define ALO_PALM_MAX_MS 4000
static inline bool alo_palm_is_meant(uint64_t down_ms, uint64_t up_ms) {
  return down_ms != 0 && up_ms - down_ms >= ALO_PALM_MIN_MS && up_ms - down_ms <= ALO_PALM_MAX_MS;
}

//! For this long after the motor stopped, the case still rings.
#define ALO_HAPTICS_RING_MS 250

//! Whether the watch's own vibration spoils what the microphone and the accelerometer get.
//! @param strength Of the motor now, 0 when off.
//! @param since_ms Since it last ran, UINT32_MAX for never.
static inline bool alo_haptics_spoil(int32_t strength, uint32_t since_ms) {
  return strength != 0 || since_ms < ALO_HAPTICS_RING_MS;
}
