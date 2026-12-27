/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include "alo_motion.h"

#include <stdlib.h>
#include <string.h>

#include <pbl/util/math.h>

#define SECONDS(_s) ((_s) * ALO_MOTION_HZ)
#define MS(_ms)     (((_ms) * ALO_MOTION_HZ) / 1000)

// Steps, in the magnitude of the acceleration less its slow average
#define STEP_HIGH        70
#define STEP_LOW         (-40)
#define STEP_MIN         MS(240)
#define STEP_MAX         MS(840)
#define STEP_RHYTHM      MS(100) //!< How much one step may differ from the last.
#define STEP_CADENCE     4       //!< Steps in rhythm that make a walk.
#define STEP_MAX_CADENCE 8
#define STEP_CROSSINGS   9 //!< Changes of sign a second. More of them are shaking.

// Sum of the variances of the three axes over a second, in mg squared
#define QUIET_VAR  150  //!< Nothing but the noise of the sensor.
#define ACTIVE_VAR 3600 //!< An arm that moves.

// Table: flat, and an average that does not even drift as a resting wrist does
#define TABLE_Z_MIN  900
#define TABLE_Z_MAX  1100
#define TABLE_XY_MAX 250
#define TABLE_DRIFT  8
#define TABLE_S      75
#define EVIDENCE_S   2 //!< Seconds of an arm moving that show a wrist.

#define WALK_ENTER_S   8
#define WALK_EXIT_S    4
#define WALK_HALT_S    180
#define TRANSIT_ENTER  180
#define TRANSIT_EXIT   60
#define TRANSIT_MAX    220
#define TYPING_ENTER   30
#define TYPING_EXIT    10
#define TYPING_MAX     60
#define FEET_ENTER     20
#define FEET_MAX       40
#define FLAT_Z         800
#define HANGING_X      700
#define CROSSINGS_MIN  4  //!< Changes of sign a second of a 2 Hz vibration...
#define CROSSINGS_MAX  16 //!< ...and of an 8 Hz one.
#define CROSSING_LEVEL 4

// Mouth: the screen looks at the face, 12 o'clock up, 75 to 90 degrees from lying flat
#define MOUTH_Y       (-620)
#define MOUTH_Z_RATIO 26 //!< Percent of the magnitude: the sine of 15 degrees.
#define MOUTH_X_MAX   750
#define MOUTH_CALM    150
#define MOUTH_HOLD    MS(520)
#define MOUTH_FROM    MS(2500) //!< It has to come from another pose within this time.
//! Whoever picks a watch up moves it as an arm does. It takes this long to be the wearer's.
#define MOUTH_WORN SECONDS(10)
#define AWAY_Y     (-250)
#define AWAY_HOLD  MS(320)

// Flick: a twist around the forearm, which is the X axis, and back
#define FLICK_SPAN     3 //!< Samples between the two that are compared.
#define FLICK_CHANGE   1100
#define FLICK_BACK_MAX MS(700)

static int32_t prv_magnitude(const struct alo_motion_sample *a) {
  uint32_t n = (uint32_t)(((int32_t)a->x * a->x) + ((int32_t)a->y * a->y) + ((int32_t)a->z * a->z));
  uint32_t root = 0;

  for (uint32_t bit = 1UL << 30; bit != 0; bit >>= 2) {
    if (n >= root + bit) {
      n -= root + bit;
      root = (root >> 1) + bit;
    } else {
      root >>= 1;
    }
  }
  return (int32_t)root;
}

void alo_motion_init(struct alo_motion *m) {
  memset(m, 0, sizeof(*m));
  m->base = 1000 * 16;
}

// -------------------------------------------------------------------------------------------------
// State

static uint32_t prv_update_body(struct alo_motion *m) {
  enum alo_body body;

  if (m->charging) {
    body = ALO_BODY_ON_CHARGER;
  } else if (!m->worn) {
    // Until something shows a wrist, there is none.
    body = (m->body == ALO_BODY_UNKNOWN && m->table_s < TABLE_S && m->wear != ALO_WEAR_OFF)
               ? ALO_BODY_UNKNOWN
               : ALO_BODY_OFF_WRIST;
  } else if (m->asleep) {
    body = ALO_BODY_ASLEEP;
  } else if (m->body == ALO_BODY_WALKING ? m->halt_run < WALK_EXIT_S
                                         : m->walk_run >= WALK_ENTER_S) {
    body = ALO_BODY_WALKING;
  } else if (m->transit >= (m->body == ALO_BODY_IN_TRANSIT ? TRANSIT_EXIT : TRANSIT_ENTER)) {
    body = ALO_BODY_IN_TRANSIT;
  } else if (m->feet >= (m->body == ALO_BODY_ON_FEET ? 1 : FEET_ENTER)) {
    body = ALO_BODY_ON_FEET;
  } else {
    body = ALO_BODY_STILL;
  }
  if (body == m->body) {
    return 0;
  }
  m->body = body;
  return ALO_MOTION_BODY;
}

static uint32_t prv_set_worn(struct alo_motion *m, bool worn) {
  m->evidence = 0;
  m->table_s = worn ? 0 : m->table_s;
  if (m->worn == worn) {
    return 0;
  }
  m->worn = worn;
  m->worn_at = m->now;
  if (!worn) {
    m->raised = false;
    m->at_mouth = false;
    m->mouth_run = 0;
    m->twist = 0;
    m->walk_run = 0;
    m->walk_s = 0;
    m->transit = 0;
    m->feet = 0;
  }
  return ALO_MOTION_WORN;
}

uint32_t alo_motion_set_wear(struct alo_motion *m, enum alo_wear wear) {
  uint32_t events = 0;

  m->wear = wear;
  if (wear == ALO_WEAR_OFF) {
    events |= prv_set_worn(m, false);
  } else if (wear == ALO_WEAR_WORN && !m->charging) {
    events |= prv_set_worn(m, true);
  }
  return events | prv_update_body(m);
}

uint32_t alo_motion_set_charging(struct alo_motion *m, bool charging) {
  uint32_t events = 0;

  if (m->charging != charging) {
    m->charging = charging;
    // Nobody charges a watch on the wrist. Off the charger, it has to show itself worn again.
    events |= prv_set_worn(m, false);
    if (!charging) {
      m->body = ALO_BODY_UNKNOWN;
      m->table_s = 0;
      return events | ALO_MOTION_BODY;
    }
  }
  return events | prv_update_body(m);
}

uint32_t alo_motion_set_asleep(struct alo_motion *m, bool asleep) {
  m->asleep = asleep;
  return prv_update_body(m);
}

// -------------------------------------------------------------------------------------------------
// Each second

static void prv_follow_table(struct alo_motion *m, const int16_t mean[3], bool quiet) {
  bool flat = quiet && abs(mean[2]) >= TABLE_Z_MIN && abs(mean[2]) <= TABLE_Z_MAX &&
              abs(mean[0]) < TABLE_XY_MAX && abs(mean[1]) < TABLE_XY_MAX;

  for (int i = 0; i < 3 && flat; i++) {
    if (m->table_s == 0) {
      m->table_min[i] = mean[i];
      m->table_max[i] = mean[i];
    }
    m->table_min[i] = PBL_MIN(m->table_min[i], mean[i]);
    m->table_max[i] = PBL_MAX(m->table_max[i], mean[i]);
    flat = m->table_max[i] - m->table_min[i] <= TABLE_DRIFT;
  }
  if (!flat) {
    m->table_s = 0;
  } else if (m->table_s < UINT16_MAX) {
    m->table_s++;
  }
}

static uint8_t prv_score(uint8_t score, int change, uint8_t max) {
  return (uint8_t)PBL_CLAMP((int)score + change, 0, (int)max);
}

static uint32_t prv_end_second(struct alo_motion *m) {
  uint32_t events = 0;
  int16_t mean[3];
  int64_t var = m->squares / m->count;

  for (int i = 0; i < 3; i++) {
    mean[i] = (int16_t)(m->sum[i] / m->count);
    var -= ((int64_t)m->sum[i] * m->sum[i]) / ((int64_t)m->count * m->count);
  }
  const bool walking = m->cadence >= STEP_CADENCE && m->now - m->last_step <= STEP_MAX &&
                       m->crossings <= STEP_CROSSINGS;
  const bool quiet = var < QUIET_VAR;
  const bool active = var >= ACTIVE_VAR;
  const bool flat = abs(mean[2]) >= FLAT_Z;
  const bool hanging = abs(mean[0]) >= HANGING_X;
  const bool vibrating = !quiet && !walking && m->crossings >= CROSSINGS_MIN &&
                         m->crossings <= CROSSINGS_MAX && var < 6 * ACTIVE_VAR;

  memset(m->sum, 0, sizeof(m->sum));
  m->squares = 0;
  m->count = 0;
  m->crossings = 0;

  prv_follow_table(m, mean, quiet);
  if (m->table_s >= TABLE_S && m->wear != ALO_WEAR_WORN) {
    events |= prv_set_worn(m, false);
  }
  m->evidence = (active || walking) ? (uint8_t)PBL_MIN(m->evidence + 1, EVIDENCE_S) : 0;
  if (!m->worn && !m->charging && m->wear != ALO_WEAR_OFF && m->evidence >= EVIDENCE_S) {
    events |= prv_set_worn(m, true);
  }

  if (walking) {
    m->walk_run = (uint8_t)PBL_MIN(m->walk_run + 1, UINT8_MAX);
    m->walk_s++;
    m->halt_run = 0;
    m->feet = FEET_ENTER;
  } else {
    m->walk_run = 0;
    if (m->halt_run < WALK_EXIT_S && ++m->halt_run == WALK_EXIT_S) {
      if (m->walk_s >= WALK_HALT_S) {
        events |= ALO_MOTION_HALTED;
      }
      m->walk_s = 0;
    }
    m->feet = prv_score(m->feet, (hanging || (active && !flat)) ? 1 : -1, FEET_MAX);
  }
  // Traffic stops, but a car never lies as still as a desk for long.
  m->transit = walking ? 0 : prv_score(m->transit, vibrating ? 1 : (quiet ? -4 : -1), TRANSIT_MAX);
  m->typing_score =
      prv_score(m->typing_score, (m->worn && flat && !quiet && !active) ? 1 : -1, TYPING_MAX);

  events |= prv_update_body(m);
  const bool typing = m->worn && !m->charging && !m->asleep && m->body != ALO_BODY_IN_TRANSIT &&
                      m->typing_score >= (m->typing ? TYPING_EXIT : TYPING_ENTER);
  if (typing != m->typing) {
    m->typing = typing;
    events |= ALO_MOTION_TYPING;
  }
  return events;
}

// -------------------------------------------------------------------------------------------------
// Each sample

static void prv_follow_steps(struct alo_motion *m, int32_t hp) {
  if (hp < STEP_LOW) {
    m->step_armed = true;
  } else if (m->step_armed && hp > STEP_HIGH) {
    const uint32_t interval = m->now - m->last_step;

    if (interval < STEP_MIN) {
      return; // The same step, ringing.
    }
    m->step_armed = false;
    // Any arm that moves has peaks. Only a walk has them at even intervals.
    if (interval > STEP_MAX) {
      m->cadence = 0;
    } else if (abs((int32_t)interval - m->interval) <= STEP_RHYTHM) {
      m->cadence = (uint8_t)PBL_MIN(m->cadence + 1, STEP_MAX_CADENCE);
    } else {
      m->cadence = (m->cadence > 2) ? (uint8_t)(m->cadence - 2) : 0;
    }
    m->interval = (uint8_t)PBL_MIN(interval, UINT8_MAX);
    m->last_step = m->now;
  }
}

static uint32_t prv_follow_mouth(struct alo_motion *m, const struct alo_motion_sample *a,
                                 int32_t magnitude, int32_t hp) {
  uint32_t events = 0;
  const bool mouth = a->y <= MOUTH_Y && abs(a->z) * 100 <= magnitude * MOUTH_Z_RATIO &&
                     abs(a->x) <= MOUTH_X_MAX && abs(hp) < MOUTH_CALM;
  const bool lowered = a->y > AWAY_Y || abs(a->x) > MOUTH_X_MAX || -a->z * 2 > magnitude;

  if (mouth) {
    m->mouth_run = (uint8_t)PBL_MIN(m->mouth_run + 1, UINT8_MAX);
  } else {
    m->mouth_run = 0;
  }
  if (lowered) {
    m->lowered_at = m->now + 1;
    m->raised = false;
  }
  if (m->mouth_run >= MOUTH_HOLD) {
    m->at_mouth = true;
    // Only an arm that was just raised: a watch that hangs on a hook has the pose too.
    if (!m->raised && m->worn && m->now - m->worn_at >= MOUTH_WORN && m->lowered_at != 0 &&
        m->now - m->lowered_at <= MOUTH_FROM + MOUTH_HOLD) {
      events |= ALO_MOTION_RAISED;
    }
    m->raised = true;
  }

  m->away_run = (a->y > AWAY_Y) ? (uint8_t)PBL_MIN(m->away_run + 1, UINT8_MAX) : 0;
  if (m->at_mouth && m->away_run >= AWAY_HOLD) {
    m->at_mouth = false;
    events |= ALO_MOTION_DROPPED;
  }
  return events;
}

static uint32_t prv_follow_flick(struct alo_motion *m, const struct alo_motion_sample *a) {
  const struct alo_motion_sample *before = &m->past[(m->now - FLICK_SPAN) & 3];

  if (m->now < SECONDS(1) || !m->worn) {
    return 0;
  }
  const int32_t dx = a->x - before->x;
  const int32_t dy = a->y - before->y;
  const int32_t dz = a->z - before->z;
  const int32_t twist = abs(dy) + abs(dz);

  if (m->twist != 0 && m->now - m->twist_at > FLICK_BACK_MAX) {
    m->twist = 0;
  }
  // Around the forearm, not along it: a swing of the arm shows on X.
  if (twist < FLICK_CHANGE || abs(dx) * 2 > twist) {
    return 0;
  }
  const uint8_t axis = (m->twist != 0) ? m->twist_axis : (abs(dy) > abs(dz) ? 1 : 2);
  const int32_t change = (axis == 1) ? dy : dz;
  const int8_t direction = (change < 0) ? -1 : 1;

  if (m->twist == 0) {
    m->twist = direction;
    m->twist_axis = axis;
    m->twist_at = m->now;
  } else if (direction != m->twist && abs(change) * 2 > FLICK_CHANGE) {
    m->twist = 0;
    return ALO_MOTION_FLICKED;
  }
  return 0;
}

uint32_t alo_motion_feed(struct alo_motion *m, const struct alo_motion_sample *sample) {
  const int32_t magnitude = prv_magnitude(sample);
  const int32_t hp = magnitude - (m->base / 16);
  uint32_t events = 0;

  m->base += ((magnitude * 16) - m->base) / 16;
  prv_follow_steps(m, hp);
  events |= prv_follow_mouth(m, sample, magnitude, hp);
  events |= prv_follow_flick(m, sample);
  m->past[m->now & 3] = *sample;

  if (abs(hp) >= CROSSING_LEVEL) {
    if ((hp < 0) != (m->last_hp < 0) && m->crossings < UINT8_MAX) {
      m->crossings++;
    }
    m->last_hp = hp;
  }
  m->sum[0] += sample->x;
  m->sum[1] += sample->y;
  m->sum[2] += sample->z;
  m->squares += ((int32_t)sample->x * sample->x) + ((int32_t)sample->y * sample->y) +
                ((int32_t)sample->z * sample->z);
  m->count++;
  m->now++;
  if (m->count == ALO_MOTION_HZ) {
    events |= prv_end_second(m);
  }
  return events;
}

void alo_motion_skip(struct alo_motion *m) {
  // Before and after do not compare.
  for (size_t i = 0; i < 4; i++) {
    m->past[i] = m->past[(m->now - 1) & 3];
  }
  m->mouth_run = 0;
  m->away_run = 0;
  m->twist = 0;
  m->step_armed = false;
  m->now++;
}
