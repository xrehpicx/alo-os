/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pebble/services/alo/alo_wire.h>

//! What the wearer's body does, and what they ask for with an arm, out of the accelerometer alone.
//! No gyroscope, no hardware and no clock in here: samples in, events out.
//!
//! The thresholds are first guesses from the datasheets and from how an arm moves. None was tuned
//! on a wrist yet.

//! Samples a second it wants. The health tracking takes the same rate.
#define ALO_MOTION_HZ 25

//! In mg. X points to 3 o'clock, Y to 12 o'clock and Z out of the screen; an axis that points up
//! reads -1000 at rest.
struct alo_motion_sample {
  int16_t x;
  int16_t y;
  int16_t z;
};

//! What the infrared wear detection says, on watches that have it.
enum alo_wear {
  ALO_WEAR_UNKNOWN, //!< Never measured, or too long ago. It does not count as worn.
  ALO_WEAR_WORN,
  ALO_WEAR_OFF,
};

//! Events, as bits.
enum {
  ALO_MOTION_BODY = 1 << 0,    //!< alo_motion_body() changed.
  ALO_MOTION_RAISED = 1 << 1,  //!< Brought to the mouth, and held there.
  ALO_MOTION_DROPPED = 1 << 2, //!< Taken away from the mouth again.
  ALO_MOTION_FLICKED = 1 << 3, //!< A sharp twist out and back.
  ALO_MOTION_HALTED = 1 << 4,  //!< Stopped after three minutes of walking or more.
  ALO_MOTION_TYPING = 1 << 5,  //!< alo_motion_is_typing() changed.
  ALO_MOTION_WORN = 1 << 6,    //!< alo_motion_is_worn() changed.
};

struct alo_motion {
  // Told from outside
  bool charging;
  bool asleep;
  enum alo_wear wear;

  enum alo_body body;
  bool worn;
  uint32_t worn_at;
  bool typing;

  // Per sample
  uint32_t now; //!< Samples since the start.
  int32_t base; //!< Slow average of the magnitude, times 16.
  bool step_armed;
  uint32_t last_step;
  uint8_t interval;
  uint8_t cadence; //!< Steps in rhythm.
  struct alo_motion_sample past[4];
  uint8_t mouth_run;
  uint8_t away_run;
  uint32_t lowered_at; //!< When the watch was last seen in another pose, plus one.
  bool raised;         //!< This stay at the mouth was reported.
  bool at_mouth;       //!< It was at the mouth, and nothing said that it left.
  int8_t twist;        //!< Direction of the first half of a flick, 0 for none.
  uint8_t twist_axis;
  uint32_t twist_at;

  // Per second
  uint8_t count;
  int32_t sum[3];
  int64_t squares;
  int32_t last_hp;
  uint8_t crossings;
  int16_t table_min[3];
  int16_t table_max[3];
  uint16_t table_s;
  uint8_t evidence;
  uint8_t walk_run;
  uint8_t halt_run;
  uint32_t walk_s;
  uint8_t transit;
  uint8_t typing_score;
  uint8_t feet;
};

void alo_motion_init(struct alo_motion *m);

//! @return Events. Unknown never counts as worn, and only a fresh ALO_WEAR_WORN keeps a watch that
//! lies still from counting as taken off.
uint32_t alo_motion_set_wear(struct alo_motion *m, enum alo_wear wear);
uint32_t alo_motion_set_charging(struct alo_motion *m, bool charging);
uint32_t alo_motion_set_asleep(struct alo_motion *m, bool asleep);

//! Feeds one sample. @return Events.
uint32_t alo_motion_feed(struct alo_motion *m, const struct alo_motion_sample *sample);

//! In place of a sample that the watch's own vibration spoiled: time goes by, nothing is learned.
void alo_motion_skip(struct alo_motion *m);

static inline enum alo_body alo_motion_body(const struct alo_motion *m) {
  return m->body;
}
//! Whether something showed that a wrist is in it. Not until then, nor after a restart.
static inline bool alo_motion_is_worn(const struct alo_motion *m) {
  return m->worn;
}
//! Whether the last second was one of a walk.
static inline bool alo_motion_is_walking(const struct alo_motion *m) {
  return m->walk_run > 0;
}
static inline bool alo_motion_is_typing(const struct alo_motion *m) {
  return m->typing;
}
