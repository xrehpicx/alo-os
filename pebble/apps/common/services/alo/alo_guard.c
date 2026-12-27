/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include "alo_guard.h"

#include <stdlib.h>

#include <pbl/util/size.h>

// Pixels from one report to the next
#define JUMP_BACK 40 //!< With a change of direction. A swipe is as fast, but keeps its direction.
#define JUMP_ANY  110
//! Reports further apart than this do not compare.
#define REPORT_MS 80
//! A finger does not lift and land elsewhere this fast.
#define RELAND_MS 60
//! This many jumps within the window mean water.
#define JUMPS_WINDOW_MS 2000
#define DRY_AFTER_MS    8000

static void prv_jumped(struct alo_wet_glass *w, uint64_t now_ms) {
  w->jumps_ms[w->next] = now_ms;
  w->next = (uint8_t)((w->next + 1U) % PBL_ARRAY_SIZE(w->jumps_ms));
  if (w->num_jumps < PBL_ARRAY_SIZE(w->jumps_ms)) {
    w->num_jumps++;
  }
  // The next to be overwritten is the oldest.
  const bool burst = w->num_jumps == PBL_ARRAY_SIZE(w->jumps_ms) &&
                     now_ms - w->jumps_ms[w->next] <= JUMPS_WINDOW_MS;
  if (burst || alo_wet_glass_is_wet(w, now_ms)) {
    w->dry_at_ms = now_ms + DRY_AFTER_MS;
  }
}

void alo_wet_glass_touch(struct alo_wet_glass *w, bool down, int16_t x, int16_t y,
                         uint64_t now_ms) {
  const int32_t dx = x - w->x;
  const int32_t dy = y - w->y;
  const int32_t distance = abs(dx) + abs(dy);

  if (!down) {
    w->down = false;
    w->lifted_ms = now_ms;
    return;
  }
  if (!w->down) {
    if (w->lifted_ms != 0 && now_ms - w->lifted_ms <= RELAND_MS && distance >= JUMP_BACK) {
      prv_jumped(w, now_ms);
    }
    w->down = true;
    w->has_step = false;
  } else if (now_ms - w->moved_ms <= REPORT_MS) {
    const bool back = w->has_step && (dx * w->step_x) + (dy * w->step_y) < 0;

    if (distance >= JUMP_ANY || (distance >= JUMP_BACK && back)) {
      prv_jumped(w, now_ms);
    }
    w->has_step = true;
    w->step_x = (int16_t)dx;
    w->step_y = (int16_t)dy;
  } else {
    w->has_step = false;
  }
  w->x = x;
  w->y = y;
  w->moved_ms = now_ms;
}

bool alo_wet_glass_is_wet(const struct alo_wet_glass *w, uint64_t now_ms) {
  return now_ms < w->dry_at_ms;
}

//! Walked without a break, after the connection was lost.
#define LEFT_WALK_MS 15000
//! Later than this, a walk has nothing to do with it.
#define LEFT_WINDOW_MS (3 * 60 * 1000)

void alo_left_phone_lost(struct alo_left_phone *l, uint64_t now_ms) {
  *l = (struct alo_left_phone){.lost = true, .lost_ms = now_ms};
}

void alo_left_phone_found(struct alo_left_phone *l) {
  *l = (struct alo_left_phone){};
}

bool alo_left_phone_follow(struct alo_left_phone *l, bool walking, uint32_t elapsed_ms,
                           uint64_t now_ms) {
  if (!l->lost) {
    return false;
  }
  l->walked_ms = walking ? l->walked_ms + elapsed_ms : 0;
  if (l->walked_ms >= LEFT_WALK_MS) {
    alo_left_phone_found(l);
    return true;
  }
  if (now_ms - l->lost_ms > LEFT_WINDOW_MS) {
    alo_left_phone_found(l);
  }
  return false;
}
