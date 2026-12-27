/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include "alo_ink.h"

#include <string.h>

#include <pbl/util/math.h>

#define MINUTES_PER_BEAT 30

static uint8_t prv_motion(enum alo_body body) {
  switch (body) {
    case ALO_BODY_WALKING:
      return 15;
    case ALO_BODY_ON_FEET:
      return 9;
    case ALO_BODY_IN_TRANSIT:
      return 6;
    case ALO_BODY_STILL:
      return 3;
    case ALO_BODY_ASLEEP:
      return 1;
    default:
      return 0; // Nobody is there to draw.
  }
}

uint8_t alo_ink_light(uint32_t lux) {
  uint8_t level = 0;

  while (lux != 0 && level < 15) {
    lux >>= 1;
    level++;
  }
  return level;
}

void alo_ink_add(struct alo_ink_well *w, uint32_t day, uint16_t minute, enum alo_body body,
                 uint32_t lux) {
  const uint8_t beat = (uint8_t)PBL_MIN(minute / MINUTES_PER_BEAT, ALO_ENSO_BEATS - 1);

  if (w->ink.day != day) {
    memset(w, 0, sizeof(*w));
    w->ink.day = day;
  }
  if (w->beat != beat) {
    w->beat = beat;
    w->minutes = 0;
    w->motion_sum = 0;
    w->light_sum = 0;
  }
  if (w->minutes == UINT8_MAX) {
    return; // The clock was set back, again and again.
  }
  w->minutes++;
  w->motion_sum += prv_motion(body);
  w->light_sum += alo_ink_light(lux);
  w->ink.motion[beat] = (uint8_t)PBL_DIV_ROUND_UP(w->motion_sum, w->minutes);
  w->ink.light[beat] = (uint8_t)(w->light_sum / w->minutes);
}
