/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! Feeds alo_motion.c from the accelerometer, and does what follows from it.
//!
//! The health tracking has the accelerometer on at the same rate already. This takes the same
//! samples in the same batches, so that the CPU wakes up no more often. Only after the wrist moved,
//! which the accelerometer tells by itself, it asks for smaller batches for a few seconds, as an
//! arm that is raised does not wait five.

#include "alo_crypto.h"
#include "alo_guard.h"
#include "alo_ink.h"
#include "alo_motion.h"
#include "alo_private.h"

#include <stdatomic.h>

#include <pbl/kernel/mutex.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/math.h>

#include <pebble/core/event_loop.h>
#include <pebble/popups/alo_ui.h>
#include <pebble/services/accel_manager.h>
#include <pebble/services/activity/activity.h>
#include <pebble/services/battery/battery_charger.h>
#ifdef CONFIG_SERVICE_HRM
#include <pebble/services/hrm/hrm_ppg.h>
#endif
#include <pebble/services/light.h>
#include <pebble/services/notifications/do_not_disturb.h>
#include <pebble/services/time.h>
#include <pebble/services/vibe_pattern.h>

PBL_LOG_MODULE_DECLARE(service_alo, CONFIG_SERVICE_ALO_LOG_LEVEL);

#define SLOW_BATCH 125 //!< Five seconds, as the health tracking takes them.
#define FAST_BATCH 5
//! How long an arm is followed closely after it moved, and after a jot.
#define FAST_MS   3000
#define SAMPLE_MS (1000 / ALO_MOTION_HZ)
//! Older than this, the wear sensor says nothing any more: a watch comes off in a second, and it
//! only measures every few minutes.
#define WEAR_FRESH_MS (90 * 1000)
#define EVENING_HOUR  20
#define MORNING_HOUR  4
#define NOON_HOUR     12
//! Eight times as bright, or as dark.
#define DOORSTEP_STEPS 3

static PBL_MUTEX_DEFINE(s_lock);
static struct {
  AccelManagerState *accel; //!< nullptr while nobody is paired.
  AccelRawData samples[SLOW_BATCH];
  bool played; //!< A test plays the samples, and the emulator's do not count.
  bool fast;
  uint64_t fast_until_ms;
  struct alo_motion motion;
  struct alo_left_phone left_phone;
  uint32_t samples_to_minute;
  uint32_t greeted_day;
  bool was_evening;
} s_sense;
// What Main reads. It never takes s_lock, which is held while calls are posted to it.
static atomic_bool s_typing;
static atomic_bool s_worn;
static atomic_uint s_lux;
static atomic_uint s_walk_light;     //!< The brightest of the walk, as alo_ink_light() has it.
static atomic_uint s_walk_light_was; //!< When it began.

// Asked for twice, they run once, and never wait for room in the queue.
static void prv_update(struct pbl_work *work);
static void prv_follow_closely(struct pbl_work *work);
static void prv_charger_changed(struct pbl_work *work);
static PBL_WORK_DEFINE(s_update_work, prv_update);
static PBL_WORK_DEFINE(s_follow_work, prv_follow_closely);
static PBL_WORK_DEFINE(s_charger_work, prv_charger_changed);

static bool prv_is_evening(void) {
  const int hour = time_util_get_minute_of_day(pbl_realtime()) / 60;
  return hour >= EVENING_HOUR || hour < MORNING_HOUR;
}

// -------------------------------------------------------------------------------------------------
// What follows

static void prv_tell_presence(void) {
  const struct alo_presence presence = {
    .body = alo_motion_body(&s_sense.motion),
    .worn = alo_motion_is_worn(&s_sense.motion),
    .asleep = alo_motion_body(&s_sense.motion) == ALO_BODY_ASLEEP,
    .charging = s_sense.motion.charging,
  };
  atomic_store(&s_worn, presence.worn);
  alo__set_presence(&presence);
}

//! The first time the wearer gets up in the morning. s_lock is held.
static void prv_follow_morning(void) {
  const enum alo_body body = alo_motion_body(&s_sense.motion);
  const time_t now = pbl_realtime();
  const int hour = time_util_get_minute_of_day(now) / 60;
  const uint32_t day = time_util_get_day(now);

  if (body != ALO_BODY_ON_FEET && body != ALO_BODY_WALKING) {
    return;
  }
  alo_signals_up();
  if (hour >= MORNING_HOUR && hour < NOON_HOUR && s_sense.greeted_day != day) {
    char line[ALO_LINE_MAX_LEN + 1];
    // Until there is a line, the morning has not been said good morning to.
    if (alo_get_line(ALO_LINE_FIRST_LIGHT, line)) {
      s_sense.greeted_day = day;
      main_work_call(alo_ui_first_light, nullptr);
    }
    alo_crypto_wipe(line, sizeof(line));
  }
}

static void prv_doorstep(void *unused) {
  const int brightest = (int)atomic_load(&s_walk_light);
  const int first = (int)atomic_load(&s_walk_light_was);
  const int after = alo_ink_light(light_get_ambient_lux());
  uint8_t what;

  if (after + DOORSTEP_STEPS <= brightest) {
    what = ALO_DOORSTEP_DARKER;
  } else if (first > 0 && after >= first + DOORSTEP_STEPS) {
    what = ALO_DOORSTEP_BRIGHTER;
  } else {
    return; // The same light, or no sensor: just a rest on the way.
  }
  const uint8_t tlv[] = {ALO_CONTEXT_DOORSTEP, 1, what};
  alo__add_context(tlv, sizeof(tlv));
}

static void prv_sample_light(void *unused) {
  atomic_store(&s_lux, light_get_ambient_lux());
}

static void prv_handle(uint32_t events) {
  if ((events & (ALO_MOTION_BODY | ALO_MOTION_WORN)) != 0) {
    prv_tell_presence();
    prv_follow_morning();
  }
  if ((events & ALO_MOTION_BODY) != 0 && alo_motion_body(&s_sense.motion) == ALO_BODY_WALKING) {
    atomic_store(&s_walk_light, alo_ink_light(atomic_load(&s_lux)));
    atomic_store(&s_walk_light_was, alo_ink_light(atomic_load(&s_lux)));
  }
  if ((events & ALO_MOTION_TYPING) != 0) {
    atomic_store(&s_typing, alo_motion_is_typing(&s_sense.motion));
  }
  if (ALO_KNOWS_LIGHT && (events & ALO_MOTION_HALTED) != 0) {
    main_work_call(prv_doorstep, nullptr);
  }
  if ((events & ALO_MOTION_FLICKED) != 0 && alo__strike_jot()) {
    (void)alo_feel(ALO_FEEL_UNDONE);
    main_work_call(alo_ui_show_note, (void *)(uintptr_t)ALO_NOTE_STRUCK);
  } else if ((events & ALO_MOTION_DROPPED) != 0 && alo_is_recording()) {
    // It was at the mouth before: whoever records with the arm hanging is not cut short.
    alo_record_stop(ALO_RECORD_REASON_USER);
    (void)alo_feel(ALO_FEEL_PAUSED);
  }
}

// -------------------------------------------------------------------------------------------------
// Once a minute, by the samples

static enum alo_wear prv_wear(void) {
#ifdef CONFIG_SERVICE_HRM
  bool worn;
  uint32_t age_ms;

  if (hrm_ppg_get_wear(&worn, &age_ms) && age_ms <= WEAR_FRESH_MS) {
    return worn ? ALO_WEAR_WORN : ALO_WEAR_OFF;
  }
#endif
  return ALO_WEAR_UNKNOWN;
}

static uint32_t prv_minute(void) {
  const time_t now = pbl_realtime();
  uint32_t events = 0;
  int32_t sleep = ActivitySleepStateUnknown;

  if (activity_get_metric(ActivityMetricSleepState, 1, &sleep)) {
    events |= alo_motion_set_asleep(&s_sense.motion, sleep == ActivitySleepStateLightSleep ||
                                                         sleep == ActivitySleepStateRestfulSleep);
  }
  const uint32_t lux = atomic_load(&s_lux);
  alo__add_ink(time_util_get_day(now), (uint16_t)time_util_get_minute_of_day(now),
               alo_motion_body(&s_sense.motion), lux);
  if (alo_motion_body(&s_sense.motion) == ALO_BODY_WALKING) {
    atomic_store(&s_walk_light, PBL_MAX(atomic_load(&s_walk_light), alo_ink_light(lux)));
  }
  if (alo_motion_is_worn(&s_sense.motion)) {
    main_work_call(prv_sample_light, nullptr); // For the next one.
  }
  // Again, for a pause that is about to run out, and for what is forgotten after hours.
  prv_tell_presence();
  alo_sense_update();
  const bool evening = prv_is_evening();
  if (evening && !s_sense.was_evening && s_sense.motion.charging) {
    main_work_call(alo_ui_nightstand, (void *)1); // It was on the charger before.
  }
  s_sense.was_evening = evening;
  if (alo_motion_body(&s_sense.motion) == ALO_BODY_WALKING) {
    alo_signals_up();
  }
  return events;
}

// -------------------------------------------------------------------------------------------------
// Samples, on SysWorkq

static bool prv_is_spoiled(uint64_t ms) {
  if (s_sense.played) {
    return false; // Nothing shook them.
  }
  // It rings on for a while after each pulse.
  return vibe_history_was_vibrating(ms) ||
         vibe_history_was_vibrating(ms - (ALO_HAPTICS_RING_MS / 2)) ||
         vibe_history_was_vibrating(ms - ALO_HAPTICS_RING_MS);
}

//! s_lock is held.
static void prv_feed(const AccelRawData *samples, uint32_t count, uint64_t first_ms) {
  uint32_t events = 0;
  bool raised = false;

  events |= alo_motion_set_wear(&s_sense.motion, prv_wear());
  for (uint32_t i = 0; i < count; i++) {
    if (prv_is_spoiled(first_ms + (i * SAMPLE_MS))) {
      alo_motion_skip(&s_sense.motion);
    } else {
      const struct alo_motion_sample sample = {
        samples[i].x,
        samples[i].y,
        samples[i].z,
      };
      const uint32_t now = alo_motion_feed(&s_sense.motion, &sample);
      // The batch may be seconds old, and an arm that was raised in it down again: only one that is
      // still up when it ends wants to talk.
      raised = (raised || (now & ALO_MOTION_RAISED) != 0) && (now & ALO_MOTION_DROPPED) == 0;
      events |= now;
    }
    if (--s_sense.samples_to_minute == 0) {
      s_sense.samples_to_minute = 60 * ALO_MOTION_HZ;
      events |= prv_minute();
    }
  }
  prv_handle(events);
  if (raised && !alo_is_recording()) {
    (void)alo__record_start_raised();
  }
  if (alo_left_phone_follow(&s_sense.left_phone, alo_motion_is_walking(&s_sense.motion),
                            count * SAMPLE_MS, pbl_uptime_ms()) &&
      !do_not_disturb_is_active()) {
    (void)alo_feel(ALO_FEEL_LEFT_PHONE);
    main_work_call(alo_ui_show_note, (void *)(uintptr_t)ALO_NOTE_LEFT_PHONE);
  }
}

static void prv_set_batch(bool fast) {
  if (s_sense.accel == nullptr || s_sense.fast == fast) {
    return;
  }
  uint64_t timestamp_ms;
  uint32_t generation;

  // What is in the buffer already would be lost with the change.
  const uint32_t count = accel_manager_get_num_samples(s_sense.accel, &timestamp_ms, &generation);
  s_sense.fast = fast;
  if (count > 0 && !s_sense.played) {
    prv_feed(s_sense.samples, PBL_MIN(count, SLOW_BATCH), timestamp_ms);
  }
  (void)accel_manager_set_sample_buffer(
      s_sense.accel, s_sense.samples,
      fast ? FAST_BATCH : PBL_MIN(SLOW_BATCH, accel_manager_get_max_samples_per_update()));
}

static void prv_samples_ready(void *context) {
  bool more = true;

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  while (more && s_sense.accel != nullptr) {
    uint64_t timestamp_ms;
    uint32_t generation;
    const uint32_t count = accel_manager_get_num_samples(s_sense.accel, &timestamp_ms, &generation);
    if (count > 0 && !s_sense.played) {
      prv_feed(s_sense.samples, PBL_MIN(count, SLOW_BATCH), timestamp_ms);
    }
    (void)accel_manager_consume_samples(s_sense.accel, count, generation, &more);
  }
  if (s_sense.fast && pbl_uptime_ms() >= s_sense.fast_until_ms && !alo_is_recording()) {
    prv_set_batch(false);
  }
  pbl_mutex_unlock(&s_lock);
}

static void prv_follow_closely(struct pbl_work *work) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (alo_motion_is_worn(&s_sense.motion) || s_sense.motion.body == ALO_BODY_UNKNOWN) {
    s_sense.fast_until_ms = pbl_uptime_ms() + FAST_MS;
    prv_set_batch(true);
  }
  pbl_mutex_unlock(&s_lock);
}

static void prv_shake(void *data, void *context) {
  if (alo_raise_is_enabled() && alo_allows_recording() && alo_is_connected()) {
    (void)pbl_work_submit(&pbl_sys_workq, &s_follow_work);
  }
}

void alo_sense_recording_changed(void) {
  alo_sense_update();
  (void)pbl_work_submit(&pbl_sys_workq, &s_follow_work);
}

static void prv_knock(void *data, void *context) {
  if (atomic_load(&s_worn)) {
    alo__gesture_mark(ALO_SOURCE_KNOCK);
  }
}

// -------------------------------------------------------------------------------------------------
// On and off

//! On Main, whose domain the subscribers are in.
static void prv_subscribe(void *data) {
  static struct pbl_wire_subscriber s_shake = {.chan = &accel_shake_chan, .fn = prv_shake};
  static struct pbl_wire_subscriber s_knock = {.chan = &accel_double_tap_chan, .fn = prv_knock};
  static bool s_shake_on;
  static bool s_knock_on;
  const bool paired = (data != nullptr);
  const bool shake = paired && alo_raise_is_enabled();
  // Only for as long as there is something to mark, as detecting them has a price.
  const bool knock = paired && alo_captures();

  if (shake != s_shake_on) {
    s_shake_on = shake;
    if (shake) {
      pbl_wire_subscribe(&s_shake);
    } else {
      pbl_wire_unsubscribe(&s_shake);
    }
  }
  if (knock != s_knock_on) {
    s_knock_on = knock;
    if (knock) {
      pbl_wire_subscribe(&s_knock);
    } else {
      pbl_wire_unsubscribe(&s_knock);
    }
  }
}

static void prv_update(struct pbl_work *work) {
  const bool wanted = alo_is_paired();

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (wanted && s_sense.accel == nullptr) {
    alo_motion_init(&s_sense.motion);
    (void)alo_motion_set_charging(&s_sense.motion, battery_is_usb_connected());
    s_sense.samples_to_minute = 60 * ALO_MOTION_HZ;
    s_sense.was_evening = prv_is_evening();
    s_sense.fast = false;
    s_sense.accel = accel_manager_data_subscribe(ACCEL_SAMPLING_25HZ, prv_samples_ready, nullptr,
                                                 PebbleTask_SysWorkq);
    (void)accel_manager_set_sample_buffer(
        s_sense.accel, s_sense.samples,
        PBL_MIN(SLOW_BATCH, accel_manager_get_max_samples_per_update()));
    prv_tell_presence();
  } else if (!wanted && s_sense.accel != nullptr) {
    (void)accel_manager_data_unsubscribe(s_sense.accel);
    s_sense.accel = nullptr;
    alo_motion_init(&s_sense.motion);
    atomic_store(&s_typing, false);
    prv_tell_presence();
  }
  pbl_mutex_unlock(&s_lock);
  main_work_call(prv_subscribe, (void *)(uintptr_t)wanted);
}

void alo_sense_update(void) {
  (void)pbl_work_submit(&pbl_sys_workq, &s_update_work);
}

static void prv_link(void *data) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (data == nullptr) {
    alo_left_phone_found(&s_sense.left_phone);
  } else if (alo_motion_is_worn(&s_sense.motion)) {
    alo_left_phone_lost(&s_sense.left_phone, pbl_uptime_ms());
  }
  pbl_mutex_unlock(&s_lock);
}

void alo_sense_link(bool connected, bool left_behind) {
  if (connected || left_behind) {
    pbl_sys_work_call(prv_link, (void *)(uintptr_t)(connected ? 0 : 1));
  }
  if (!connected) {
    alo_sense_update();
  }
}

static void prv_charger_changed(struct pbl_work *work) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const uint32_t events = alo_motion_set_charging(&s_sense.motion, battery_is_usb_connected());
  prv_handle(events);
  pbl_mutex_unlock(&s_lock);
}

static void prv_battery_connection(void *data, void *context) {
  const bool charging = battery_is_usb_connected();

  (void)pbl_work_submit(&pbl_sys_workq, &s_charger_work);
  alo_ui_nightstand((void *)(uintptr_t)(charging && alo_is_paired() && prv_is_evening()));
}

bool alo_softens_alerts(void) {
  return atomic_load(&s_typing) && !alo_is_ghost();
}

void alo_sense_init(void) {
  static struct pbl_wire_subscriber s_battery = {
    .chan = &battery_connection_chan,
    .fn = prv_battery_connection
  };

  pbl_wire_subscribe(&s_battery);
  alo_sense_update();
}

#ifdef CONFIG_SERVICE_ALO_TEST_RESET
// The console runs on SysWorkq, as the real samples do.
void alo__test_play(const AccelRawData *samples, uint32_t count) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_sense.played = (samples != nullptr);
  if (samples == nullptr) {
    alo_motion_init(&s_sense.motion);
    prv_tell_presence();
  } else {
    prv_feed(samples, count, pbl_realtime_ms());
  }
  pbl_mutex_unlock(&s_lock);
}
#endif
