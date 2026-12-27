/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include "alo_crypto.h"
#include "alo_private.h"
#include "alo_session.h"
#include "alo_store.h"

#include <errno.h>
#include <stdatomic.h>
#include <string.h>

#include <pbl/kernel/mutex.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/size.h>
#include <pbl/version.h>

#include <pebble/core/event_loop.h>
#include <pebble/popups/alo_ui.h>
#include <pebble/services/alo/alo.h>
#include <pebble/services/alo/alo_indicator.h>
#include <pebble/services/battery/battery_state.h>
#include <pebble/services/mic_manager.h>
#include <pebble/services/notifications/do_not_disturb.h>
#include <pebble/services/time.h>
#include <pebble/services/touch/touch_session.h>
#include <pebble/services/vibe_pattern.h>
#include <pebble/system/firmware_metadata.h>
#include <pebble/system/version.h>

PBL_LOG_MODULE_DEFINE(service_alo, CONFIG_SERVICE_ALO_LOG_LEVEL);

//! Bump when the attributes of the GATT service change, for bonded phones to look again.
#define GATT_REVISION 1

#define PROMPT_TIMEOUT_MS    60000
#define INDICATOR_TIMEOUT_MS 2000
#define RETRY_MS             250
#define SAVE_RETRY_MS        10000
#define MAX_DECLINES         3
#define STRIKE_WINDOW_S      60

PBL_WIRE_CHANNEL_DEFINE(alo_chan);

enum record_phase {
  RECORD_IDLE,
  RECORD_WAIT_INDICATOR, //!< The microphone stays off until the recording bar is on screen.
  RECORD_RUNNING,
};

//! Messages that wait for SysWorkq, so that no caller needs the stack to encrypt them.
enum {
  SEND_STATUS = 1 << 0,
  SEND_LOCK = 1 << 1,
  SEND_GHOST = 1 << 2,
  SEND_GHOST_OFF_REQUEST = 1 << 3,
  SEND_RECORD_STATE = 1 << 4,
  SEND_UNPAIR = 1 << 5,
};

//! Guards what follows. The microphone manager calls back with its own locks held, so it is never
//! called with this one held.
static PBL_MUTEX_DEFINE(s_lock);
static struct {
  struct alo_store_state store;
  struct alo_session session;
  struct alo_event events[ALO_MAX_EVENTS];
  uint8_t num_events;
  uint16_t events_sent; //!< Bit per event sent in this session.
  uint8_t send;
  uint8_t declines;
  bool unsaved; //!< The state on flash is behind: it is tried again.
  uint16_t phone_state;
  bool has_enso;
  struct alo_enso enso;
  uint64_t enso_until_ms;
  enum record_phase phase;
  uint16_t stream_id;
  struct alo_record_state record_state;
} s_alo;

//! Read by every microphone client and by touch, from any task and also before alo_init().
static atomic_bool s_locked = true;
static atomic_bool s_ghost = true;
//! Whether the recording bar is due. Read for each frame that goes to the display.
static atomic_bool s_recording;

static void prv_send_work(struct pbl_work *work);
static void prv_prompt_timeout(struct pbl_work *work);
static void prv_indicator_timeout(struct pbl_work *work);
static PBL_DELAYED_WORK_DEFINE(s_send_work, prv_send_work);
static PBL_DELAYED_WORK_DEFINE(s_prompt_work, prv_prompt_timeout);
static PBL_DELAYED_WORK_DEFINE(s_indicator_work, prv_indicator_timeout);

static void prv_changed(void) {
  pbl_wire_publish(&alo_chan, nullptr);
}

static void prv_schedule_send(uint32_t delay_ms) {
  pbl_delayed_work_reschedule(&pbl_sys_workq, &s_send_work, PBL_MSEC(delay_ms));
}

// -------------------------------------------------------------------------------------------------
// Sending. s_lock is held.

static bool prv_send_sealed(uint8_t opcode, const void *payload, size_t len) {
  uint8_t frame[ALO_SEALED_OVERHEAD + 1 + ALO_EVENT_MAX_LEN];

  if (!s_alo.session.open || len > ALO_EVENT_MAX_LEN) {
    return true; // Nobody to send it to.
  }
  frame[ALO_SEALED_HEADER_LEN] = opcode;
  if (len > 0) {
    memcpy(&frame[ALO_SEALED_HEADER_LEN + 1], payload, len);
  }
  const size_t frame_len = alo_session_seal(&s_alo.session, ALO_CHANNEL_CONTROL, frame, 1 + len);
  return frame_len == 0 || alo_gatt_notify(ALO_CHANNEL_CONTROL, frame, frame_len) != -ENOMEM;
}

static bool prv_send_status(void) {
  uint8_t payload[ALO_STATUS_LEN];
  const BatteryChargeState battery = battery_get_charge_state();
  const struct alo_status status = {
    .flags = (uint16_t)((s_locked ? ALO_STATUS_LOCKED : 0) | (s_ghost ? ALO_STATUS_GHOST : 0) |
                        (s_alo.phase == RECORD_RUNNING ? ALO_STATUS_RECORDING : 0) |
                        (battery.is_charging ? ALO_STATUS_CHARGING : 0) |
                        (do_not_disturb_is_active() ? ALO_STATUS_QUIET : 0)),
    .battery_percent = battery.charge_percent,
    .pending_events = s_alo.num_events,
    .lock_epoch = s_alo.store.lock_epoch,
    .stream_id = (s_alo.phase == RECORD_RUNNING) ? s_alo.stream_id : 0,
    .utc_ms = pbl_realtime_ms(),
    .mono_ms = pbl_uptime_ms(),
  };

  return prv_send_sealed(ALO_OP_STATUS, payload, alo_wire_put_status(payload, &status));
}

static bool prv_send_epoch(uint8_t opcode, const uint8_t *on) {
  uint8_t payload[5];
  size_t len = 0;

  if (on != nullptr) {
    payload[len++] = *on;
  }
  for (int i = 0; i < 4; i++) {
    payload[len++] = (uint8_t)(s_alo.store.lock_epoch >> (8 * i));
  }
  return prv_send_sealed(opcode, payload, len);
}

static bool prv_send_flag(uint8_t flag) {
  uint8_t record_state[ALO_RECORD_STATE_LEN];
  uint8_t on;

  switch (flag) {
    case SEND_STATUS:
      return prv_send_status();
    case SEND_LOCK:
      return prv_send_epoch(ALO_OP_LOCK, nullptr);
    case SEND_GHOST:
      on = s_ghost ? 1 : 0;
      return prv_send_epoch(ALO_OP_GHOST_MODE, &on);
    case SEND_GHOST_OFF_REQUEST:
      on = 0;
      return prv_send_epoch(ALO_OP_GHOST_MODE, &on);
    case SEND_RECORD_STATE:
      return prv_send_sealed(ALO_OP_RECORD_STATE, record_state,
                             alo_wire_put_record_state(record_state, &s_alo.record_state));
    case SEND_UNPAIR:
      return prv_send_sealed(ALO_OP_UNPAIR, nullptr, 0);
    default:
      return true;
  }
}

//! @return false if something is left for later.
static bool prv_send_pending(void) {
  for (uint8_t flag = SEND_STATUS; flag <= SEND_UNPAIR; flag <<= 1) {
    if ((s_alo.send & flag) != 0) {
      if (!prv_send_flag(flag)) {
        return false;
      }
      s_alo.send &= (uint8_t)~flag;
    }
  }
  if (!s_alo.session.open) {
    return true;
  }
  for (uint8_t i = 0; i < s_alo.num_events; i++) {
    if ((s_alo.events_sent & (1U << i)) == 0) {
      uint8_t payload[ALO_EVENT_MAX_LEN];
      const size_t len = alo_wire_put_event(payload, &s_alo.events[i]);
      if (!prv_send_sealed(s_alo.events[i].opcode, payload, len)) {
        return false;
      }
      s_alo.events_sent |= (uint16_t)(1U << i);
    }
  }
  return true;
}

static void prv_send_work(struct pbl_work *work) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool sent = prv_send_pending();
  if (s_alo.unsaved) {
    s_alo.unsaved = !alo_store_save(&s_alo.store);
  }
  const bool saved = !s_alo.unsaved;
  pbl_mutex_unlock(&s_lock);
  if (!sent || !saved) {
    prv_schedule_send(sent ? SAVE_RETRY_MS : RETRY_MS);
  }
}

static void prv_send_result(uint8_t opcode, enum alo_result result, uint32_t counter) {
  uint8_t payload[ALO_RESULT_LEN];

  (void)prv_send_sealed(ALO_OP_RESULT, payload,
                        alo_wire_put_result(payload, opcode, result, counter));
}

// -------------------------------------------------------------------------------------------------
// Privacy Lock and Ghost Mode

//! Everything the watch holds of the user's day. s_lock is held.
static void prv_wipe_day(void) {
  s_alo.has_enso = false;
  alo_crypto_wipe(&s_alo.enso, sizeof(s_alo.enso));
  s_alo.phone_state = 0;
}

//! Saves the state, now or as soon as it can be. s_lock is held.
static bool prv_save(void) {
  s_alo.unsaved = !alo_store_save(&s_alo.store);
  if (s_alo.unsaved) {
    PBL_LOG_ERR("Could not save the state");
  }
  return !s_alo.unsaved;
}

//! Whoever has the microphone and may not any longer. Never with s_lock held.
static void prv_silence(enum alo_record_reason reason) {
  alo_record_stop(reason);
  mic_manager_stop_forbidden();
}

//! @param from_watch Whether the phone has to be told.
static enum alo_error prv_lock(bool from_watch) {
  struct alo_session_output out = {};
  bool saved = true;

  // First of all, so that whatever runs meanwhile already sees it.
  atomic_store(&s_locked, true);
  prv_silence(ALO_RECORD_REASON_LOCKED);

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  // Again, should an unlock have been under way.
  atomic_store(&s_locked, true);
  prv_wipe_day();
  if (s_alo.session.step != ALO_PAIR_IDLE) {
    alo_session_abort_pairing(&s_alo.session, ALO_PAIR_ABORT_LOCKED, &out);
    (void)alo_gatt_notify(ALO_CHANNEL_CONTROL, out.reply, out.reply_len);
  }
  if (!s_alo.store.locked) {
    s_alo.store.locked = 1;
    s_alo.store.lock_epoch++;
    saved = prv_save();
    if (from_watch) {
      s_alo.send |= SEND_LOCK;
    }
  }
  pbl_mutex_unlock(&s_lock);

  prv_silence(ALO_RECORD_REASON_LOCKED);
  if (out.event == ALO_SESSION_PAIR_ENDED) {
    main_work_call(alo_ui_pairing_ended, nullptr);
  }
  prv_schedule_send(0);
  prv_changed();
  return saved ? ALO_OK : ALO_ERR_FAILED;
}

enum alo_error alo_lock(void) {
  if (!alo_is_paired()) {
    return ALO_ERR_NOT_PAIRED; // Nobody could unlock it.
  }
  return prv_lock(true /* from_watch */);
}

//! s_lock is held.
static enum alo_result prv_unlock(uint32_t epoch) {
  if (epoch != s_alo.store.lock_epoch) {
    return ALO_RESULT_STALE; // The wearer locked again since the phone last heard.
  }
  s_alo.store.locked = 0;
  if (!alo_store_save(&s_alo.store)) {
    s_alo.store.locked = 1;
    return ALO_RESULT_FAILED;
  }
  atomic_store(&s_locked, false);
  return ALO_RESULT_OK;
}

//! Turning it on always works; turning it off is for the phone, which has to know of the last time
//! it was turned on.
static enum alo_result prv_set_ghost(bool ghost, uint32_t epoch, bool from_watch) {
  enum alo_result result = ALO_RESULT_OK;

  if (ghost) {
    atomic_store(&s_ghost, true);
    prv_silence(ALO_RECORD_REASON_GHOST);
  }
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (ghost) {
    atomic_store(&s_ghost, true);
  }
  if (ghost && !s_alo.store.ghost) {
    s_alo.store.ghost = 1;
    s_alo.store.lock_epoch++;
    if (!prv_save()) {
      result = ALO_RESULT_FAILED;
    }
    if (from_watch) {
      s_alo.send |= SEND_GHOST;
    }
  } else if (!ghost && s_alo.store.ghost) {
    if (epoch != s_alo.store.lock_epoch) {
      result = ALO_RESULT_STALE;
    } else {
      s_alo.store.ghost = 0;
      if (alo_store_save(&s_alo.store)) {
        atomic_store(&s_ghost, false);
      } else {
        s_alo.store.ghost = 1;
        result = ALO_RESULT_FAILED;
      }
    }
  }
  pbl_mutex_unlock(&s_lock);
  if (ghost) {
    prv_silence(ALO_RECORD_REASON_GHOST);
  }
  prv_schedule_send(0);
  prv_changed();
  return result;
}

enum alo_error alo_set_ghost(bool ghost) {
  if (!alo_is_paired()) {
    return ALO_ERR_NOT_PAIRED;
  }
  if (ghost) {
    return prv_set_ghost(true, 0, true) == ALO_RESULT_OK ? ALO_OK : ALO_ERR_FAILED;
  }
  if (!alo_is_connected()) {
    return ALO_ERR_NOT_CONNECTED;
  }
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_alo.send |= SEND_GHOST_OFF_REQUEST;
  pbl_mutex_unlock(&s_lock);
  prv_schedule_send(0);
  return ALO_OK;
}

bool alo_is_locked(void) {
  return atomic_load(&s_locked);
}

bool alo_is_ghost(void) {
  return atomic_load(&s_ghost);
}

bool alo_allows_microphone(void) {
  return !alo_is_locked();
}

bool alo_allows_recording(void) {
  return !alo_is_locked() && !alo_is_ghost();
}

// -------------------------------------------------------------------------------------------------
// Marks, strikes and stops

//! s_lock is held.
static void prv_remove_event(uint8_t index) {
  const uint16_t below = (uint16_t)((1U << index) - 1U);

  memmove(&s_alo.events[index], &s_alo.events[index + 1],
          (s_alo.num_events - index - 1U) * sizeof(s_alo.events[0]));
  s_alo.num_events--;
  s_alo.events_sent =
      (uint16_t)((s_alo.events_sent & below) | ((s_alo.events_sent >> 1) & (uint16_t)~below));
}

//! Makes room for one more. A strike is the last to go: it asks for something to be forgotten.
//! s_lock is held.
static void prv_make_room(void) {
  uint8_t index = 0;

  if (s_alo.num_events < ALO_MAX_EVENTS) {
    return;
  }
  for (uint8_t i = 0; i < s_alo.num_events; i++) {
    if (s_alo.events[i].opcode != ALO_OP_STRIKE_THAT) {
      index = i;
      break;
    }
  }
  PBL_LOG_WRN("Dropping event %" PRIu32 ": too many wait", s_alo.events[index].id);
  prv_remove_event(index);
}

static enum alo_error prv_add_event(uint8_t opcode, enum alo_event_source source,
                                    uint16_t window_s) {
  const uint32_t audio_seq = alo_audio_next_seq();

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (!s_alo.store.paired) {
    pbl_mutex_unlock(&s_lock);
    return ALO_ERR_NOT_PAIRED;
  }
  prv_make_room();
  const bool recording = (s_alo.phase == RECORD_RUNNING);
  s_alo.events[s_alo.num_events] = (struct alo_event){
    .opcode = opcode,
    .source = (uint8_t)source,
    .flags = s_alo.session.open ? 0 : ALO_EVENT_LATE,
    .stream_id = recording ? s_alo.stream_id : 0,
    .window_s = window_s,
    .id = s_alo.store.next_event_id++,
    .audio_seq = recording ? audio_seq : 0,
    .utc_ms = pbl_realtime_ms(),
    .mono_ms = pbl_uptime_ms(),
  };
  s_alo.events_sent &= (uint16_t)~(1U << s_alo.num_events);
  s_alo.num_events++;
  const bool saved =
      alo_store_save_events(s_alo.events, s_alo.num_events) && alo_store_save(&s_alo.store);
  pbl_mutex_unlock(&s_lock);

  prv_schedule_send(0);
  prv_changed();
  return saved ? ALO_OK : ALO_ERR_FAILED;
}

enum alo_error alo_mark(enum alo_event_source source) {
  if (alo_is_locked()) {
    return ALO_ERR_LOCKED;
  }
  if (alo_is_ghost()) {
    return ALO_ERR_GHOST;
  }
  return prv_add_event(ALO_OP_MARK, source, 0);
}

enum alo_error alo_strike_that(enum alo_event_source source) {
  return prv_add_event(ALO_OP_STRIKE_THAT, source, STRIKE_WINDOW_S);
}

enum alo_error alo_ask_stop(enum alo_event_source source) {
  // Pointless later, so it is not kept.
  return alo_is_connected() ? prv_add_event(ALO_OP_THE_ASK_STOP, source, 0) : ALO_ERR_NOT_CONNECTED;
}

//! s_lock is held.
static void prv_ack_event(uint32_t id) {
  for (uint8_t i = 0; i < s_alo.num_events; i++) {
    if (s_alo.events[i].id == id) {
      prv_remove_event(i);
      (void)alo_store_save_events(s_alo.events, s_alo.num_events);
      return;
    }
  }
}

// -------------------------------------------------------------------------------------------------
// Recording

enum alo_error alo_record_start(void) {
  enum alo_error error = ALO_OK;

#ifdef CONFIG_TOUCH
  if (!touch_session_is_engaged()) {
    return ALO_ERR_NOT_ENGAGED;
  }
#endif
  if (mic_manager_is_busy()) {
    return ALO_ERR_MIC;
  }
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (alo_is_locked()) {
    error = ALO_ERR_LOCKED;
  } else if (alo_is_ghost()) {
    error = ALO_ERR_GHOST;
  } else if (!s_alo.store.paired) {
    error = ALO_ERR_NOT_PAIRED;
  } else if (!s_alo.session.open) {
    error = ALO_ERR_NOT_CONNECTED;
  } else if (s_alo.phase != RECORD_IDLE) {
    error = ALO_ERR_MIC;
  } else {
    s_alo.phase = RECORD_WAIT_INDICATOR;
    atomic_store(&s_recording, true);
    s_alo.stream_id = (s_alo.stream_id == UINT16_MAX) ? 1 : (uint16_t)(s_alo.stream_id + 1);
  }
  pbl_mutex_unlock(&s_lock);

  if (error == ALO_OK) {
    pbl_delayed_work_reschedule(&pbl_sys_workq, &s_indicator_work, PBL_MSEC(INDICATOR_TIMEOUT_MS));
    main_work_call(alo_ui_recording_changed, nullptr);
    prv_changed();
  }
  return error;
}

static void prv_begin_recording(void *unused) {
  struct alo_record_state state = {};

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool wanted = (s_alo.phase == RECORD_WAIT_INDICATOR) && alo_allows_recording();
  const uint16_t stream_id = s_alo.stream_id;
  pbl_mutex_unlock(&s_lock);
  if (!wanted) {
    return;
  }
  pbl_delayed_work_cancel(&s_indicator_work);
  if (!alo_audio_start(stream_id, &state)) {
    alo_record_stop(ALO_RECORD_REASON_INTERRUPTED);
    return;
  }

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool still_wanted = (s_alo.phase == RECORD_WAIT_INDICATOR) &&
                            (s_alo.stream_id == stream_id) && alo_allows_recording();
  if (still_wanted) {
    s_alo.phase = RECORD_RUNNING;
    s_alo.record_state = state;
    // Audio is sent from this queue too, so this goes out before the first of it.
    s_alo.send |= SEND_RECORD_STATE;
    (void)prv_send_pending();
  }
  pbl_mutex_unlock(&s_lock);

  if (!still_wanted) {
    alo_audio_stop(false /* flush */);
    return;
  }
  alo_gatt_set_fast(true);
  prv_changed();
}

void alo_indicator_on_screen(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool waiting = (s_alo.phase == RECORD_WAIT_INDICATOR);
  pbl_mutex_unlock(&s_lock);
  if (waiting) {
    pbl_sys_work_call(prv_begin_recording, nullptr);
  }
}

static void prv_indicator_timeout(struct pbl_work *work) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool waiting = (s_alo.phase == RECORD_WAIT_INDICATOR);
  pbl_mutex_unlock(&s_lock);
  if (waiting) {
    PBL_LOG_ERR("The recording bar did not get on screen: not recording");
    alo_record_stop(ALO_RECORD_REASON_INTERRUPTED);
  }
}

void alo_record_stop(enum alo_record_reason reason) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const enum record_phase phase = s_alo.phase;
  s_alo.phase = RECORD_IDLE;
  pbl_mutex_unlock(&s_lock);
  if (phase == RECORD_IDLE) {
    return;
  }

  // The last frames of a recording cut short by privacy are not sent.
  const bool flush = (reason == ALO_RECORD_REASON_USER) || (reason == ALO_RECORD_REASON_PHONE);
  alo_audio_stop(flush && phase == RECORD_RUNNING);
  alo_gatt_set_fast(false);

  if (phase == RECORD_RUNNING) {
    pbl_mutex_lock(&s_lock, PBL_FOREVER);
    s_alo.record_state.recording = false;
    s_alo.record_state.reason = (uint8_t)reason;
    s_alo.record_state.utc_ms = pbl_realtime_ms();
    s_alo.record_state.mono_ms = pbl_uptime_ms();
    s_alo.send |= SEND_RECORD_STATE;
    pbl_mutex_unlock(&s_lock);
    prv_schedule_send(0);
  }
  // Only now: the bar outlasts the microphone. Another recording may have started meanwhile.
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  atomic_store(&s_recording, s_alo.phase != RECORD_IDLE);
  pbl_mutex_unlock(&s_lock);
  main_work_call(alo_ui_recording_changed, nullptr);
  prv_changed();
}

int alo__send_audio(const uint8_t *packet, size_t len) {
  uint8_t frame[ALO_FRAME_MAX];
  int ret = 0;

  if (len > ALO_PLAIN_MAX) {
    return -EINVAL;
  }
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (alo_allows_recording()) {
    memcpy(&frame[ALO_SEALED_HEADER_LEN], packet, len);
    const size_t frame_len = alo_session_seal(&s_alo.session, ALO_CHANNEL_AUDIO, frame, len);
    if (frame_len > 0) {
      ret = alo_gatt_notify(ALO_CHANNEL_AUDIO, frame, frame_len);
    }
    alo_crypto_wipe(frame, sizeof(frame));
  }
  pbl_mutex_unlock(&s_lock);
  return ret;
}

static void prv_audio_interrupted(void *unused) {
  alo_record_stop(ALO_RECORD_REASON_INTERRUPTED);
}

void alo__audio_interrupted(void) {
  pbl_sys_work_call(prv_audio_interrupted, nullptr);
}

bool alo_is_recording(void) {
  return atomic_load(&s_recording);
}

// -------------------------------------------------------------------------------------------------
// What the app sends

static void prv_play_haptic(const struct alo_haptic *haptic) {
  for (uint8_t i = 0; i < haptic->count; i++) {
    (void)vibe_pattern_enqueue_step(haptic->segments_ms[i], (i % 2) == 0);
  }
  vibe_pattern_trigger_start();
}

//! Commands that only touch the state. s_lock is held.
static enum alo_result prv_handle_simple(uint8_t opcode, const uint8_t *payload, size_t len) {
  struct alo_haptic haptic;

  switch (opcode) {
    case ALO_OP_STATUS_REQUEST:
      s_alo.send |= SEND_STATUS;
      return ALO_RESULT_OK;
    case ALO_OP_PHONE_STATE:
      if (len != 2 || (alo_get_u16(payload) & ~ALO_PHONE_KNOWN) != 0) {
        return ALO_RESULT_INVALID;
      }
      if (alo_is_locked()) {
        return ALO_RESULT_LOCKED;
      }
      s_alo.phone_state = alo_get_u16(payload);
      return ALO_RESULT_OK;
    case ALO_OP_UNLOCK:
      return (len == 4) ? prv_unlock(alo_get_u32(payload)) : ALO_RESULT_INVALID;
    case ALO_OP_EVENT_ACK:
      if (len != 4) {
        return ALO_RESULT_INVALID;
      }
      prv_ack_event(alo_get_u32(payload));
      return ALO_RESULT_OK;
    case ALO_OP_HAPTIC_ALERT:
      if (!alo_wire_get_haptic(payload, len, &haptic)) {
        return ALO_RESULT_INVALID;
      }
      if (alo_is_locked()) {
        return ALO_RESULT_LOCKED;
      }
      if (do_not_disturb_is_active()) {
        return ALO_RESULT_QUIET;
      }
      prv_play_haptic(&haptic);
      return ALO_RESULT_OK;
    default:
      return ALO_RESULT_UNSUPPORTED;
  }
}

//! s_lock is held.
static void prv_forget(void) {
  (void)alo_store_erase();
  const uint8_t gatt_revision = s_alo.store.gatt_revision;
  memset(&s_alo.store, 0, sizeof(s_alo.store));
  s_alo.store.version = ALO_STORE_VERSION;
  s_alo.store.welcomed = 1;
  s_alo.store.gatt_revision = gatt_revision;
  (void)alo_store_save(&s_alo.store);
  s_alo.num_events = 0;
  s_alo.events_sent = 0;
  s_alo.send = 0;
  prv_wipe_day();
  alo_session_reset(&s_alo.session);
  atomic_store(&s_ghost, false);
  atomic_store(&s_locked, false);
}

static void prv_handle_command(uint8_t opcode, const uint8_t *payload, size_t len,
                               uint32_t counter) {
  enum alo_result result;

  // These stop the microphone, which must not happen with s_lock held.
  switch (opcode) {
    case ALO_OP_LOCK:
      result = (prv_lock(false /* from_watch */) == ALO_OK) ? ALO_RESULT_OK : ALO_RESULT_FAILED;
      break;
    case ALO_OP_GHOST_MODE:
      result = (len == 5 && payload[0] <= 1)
                   ? prv_set_ghost(payload[0] == 1, alo_get_u32(&payload[1]), false)
                   : ALO_RESULT_INVALID;
      break;
    case ALO_OP_RECORD_STOP:
      alo_record_stop(ALO_RECORD_REASON_PHONE);
      result = ALO_RESULT_OK;
      break;
    case ALO_OP_UNPAIR:
      if (alo_is_locked()) {
        result = ALO_RESULT_LOCKED; // It would be a way around the lock.
        break;
      }
      alo_record_stop(ALO_RECORD_REASON_LINK);
      pbl_mutex_lock(&s_lock, PBL_FOREVER);
      prv_send_result(opcode, ALO_RESULT_OK, counter);
      prv_forget();
      pbl_mutex_unlock(&s_lock);
      return;
    default:
      pbl_mutex_lock(&s_lock, PBL_FOREVER);
      result = prv_handle_simple(opcode, payload, len);
      pbl_mutex_unlock(&s_lock);
      break;
  }

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  prv_send_result(opcode, result, counter);
  pbl_mutex_unlock(&s_lock);
}

//! What to have on the screen, once s_lock is released: posting to Main may wait for it, and it may
//! be waiting for s_lock.
struct ui_update {
  pbl_work_call_fn_t fn;
  void *data;
};

static void prv_update_ui(const struct ui_update *update) {
  if (update->fn != nullptr) {
    main_work_call(update->fn, update->data);
  }
}

//! Follows up on a clear frame. s_lock is held.
static struct ui_update prv_handle_output(struct alo_session_output *out) {
  struct ui_update update = {};
  const enum alo_session_event event = out->event;

  if (event == ALO_SESSION_PAIRED) {
    const struct alo_store_state before = s_alo.store;

    memcpy(s_alo.store.key, out->new_key, sizeof(s_alo.store.key));
    alo_crypto_wipe(out->new_key, sizeof(out->new_key));
    s_alo.store.version = ALO_STORE_VERSION;
    s_alo.store.paired = 1;
    s_alo.store.welcomed = 1;
    const bool saved = alo_store_save(&s_alo.store);
    if (!saved) {
      s_alo.store = before;
    }
    s_alo.declines = 0;
    alo_session_key_saved(&s_alo.session, s_alo.store.key, saved, out);
    pbl_delayed_work_cancel(&s_prompt_work);
    update = (struct ui_update){alo_ui_pairing_ended, (void *)(uintptr_t)saved};
  }
  if (out->reply_len > 0) {
    (void)alo_gatt_notify(ALO_CHANNEL_CONTROL, out->reply, out->reply_len);
  }
  if (event == ALO_SESSION_SHOW_CODE) {
    pbl_delayed_work_reschedule(&pbl_sys_workq, &s_prompt_work, PBL_MSEC(PROMPT_TIMEOUT_MS));
    update = (struct ui_update){alo_ui_show_pairing, (void *)(uintptr_t)s_alo.session.code};
  } else if (event == ALO_SESSION_PAIR_ENDED) {
    pbl_delayed_work_cancel(&s_prompt_work);
    update = (struct ui_update){alo_ui_pairing_ended, nullptr};
  } else if (event == ALO_SESSION_OPENED) {
    PBL_LOG_DBG("Session open");
    s_alo.events_sent = 0;
    s_alo.phone_state = 0;
    // The app learns of a lock it missed before anything else.
    s_alo.send = SEND_STATUS;
    prv_schedule_send(0);
  }
  return update;
}

enum alo_write_result alo__handle_control(uint8_t *frame, size_t len, bool bonded_link, bool wait) {
  struct alo_session_output out;
  size_t plain_len;
  uint32_t counter;

  if (len < ALO_CLEAR_HEADER_LEN || len > ALO_FRAME_MAX) {
    return ALO_WRITE_MALFORMED;
  }
  if (frame[0] == ALO_PROTO_VERSION && frame[1] == ALO_FRAME_SEALED) {
    pbl_mutex_lock(&s_lock, PBL_FOREVER);
    uint8_t *plain =
        alo_session_open(&s_alo.session, ALO_CHANNEL_CONTROL, frame, len, &plain_len, &counter);
    pbl_mutex_unlock(&s_lock);
    if (plain == nullptr) {
      return ALO_WRITE_NO_SESSION;
    }
    prv_handle_command(plain[0], &plain[1], plain_len - 1, counter);
    prv_schedule_send(0);
    prv_changed();
    return ALO_WRITE_OK;
  }

  const bool pairing = frame[2] <= ALO_OP_PAIR_ABORT;
  if (pairing && !bonded_link) {
    return ALO_WRITE_NEEDS_BOND;
  }
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (frame[2] == ALO_OP_PAIR_START && s_alo.declines >= MAX_DECLINES) {
    const uint8_t reason = ALO_PAIR_ABORT_DECLINED;
    out = (struct alo_session_output){};
    out.reply_len = alo_wire_put_clear(out.reply, sizeof(out.reply), ALO_OP_PAIR_ABORT, &reason, 1);
  } else if (frame[2] == ALO_OP_AUTH_HELLO && wait) {
    const uint8_t reason = ALO_AUTH_FAIL_WAIT;
    out = (struct alo_session_output){};
    out.reply_len = alo_wire_put_clear(out.reply, sizeof(out.reply), ALO_OP_AUTH_FAIL, &reason, 1);
  } else {
    alo_session_handle_clear(&s_alo.session, frame, len,
                             s_alo.store.paired ? s_alo.store.key : nullptr, alo_is_locked(), &out);
  }
  const struct ui_update update = prv_handle_output(&out);
  pbl_mutex_unlock(&s_lock);
  prv_update_ui(&update);
  prv_changed();
  return ALO_WRITE_OK;
}

enum alo_write_result alo__handle_enso(uint8_t *frame, size_t len) {
  struct alo_enso enso;
  enum alo_result result;
  size_t plain_len;
  uint32_t counter;

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const uint8_t *plain =
      alo_session_open(&s_alo.session, ALO_CHANNEL_ENSO, frame, len, &plain_len, &counter);
  if (plain == nullptr) {
    pbl_mutex_unlock(&s_lock);
    return ALO_WRITE_NO_SESSION;
  }
  if (!alo_wire_get_enso(plain, plain_len, &enso)) {
    result = ALO_RESULT_INVALID;
  } else if (alo_is_locked()) {
    result = ALO_RESULT_LOCKED;
  } else {
    s_alo.enso = enso;
    s_alo.enso_until_ms = pbl_uptime_ms() + (uint64_t)enso.ttl_min * 60U * 1000U;
    s_alo.has_enso = true;
    result = ALO_RESULT_OK;
  }
  prv_send_result(ALO_OP_ENSO, result, counter);
  pbl_mutex_unlock(&s_lock);
  prv_changed();
  return ALO_WRITE_OK;
}

void alo__handle_disconnected(void) {
  alo_record_stop(ALO_RECORD_REASON_LINK);
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool prompting = (s_alo.session.step != ALO_PAIR_IDLE);
  alo_session_reset(&s_alo.session);
  s_alo.phone_state = 0;
  s_alo.send = 0;
  s_alo.events_sent = 0;
  pbl_mutex_unlock(&s_lock);
  if (prompting) {
    pbl_delayed_work_cancel(&s_prompt_work);
    main_work_call(alo_ui_pairing_ended, nullptr);
  }
  prv_changed();
}

// -------------------------------------------------------------------------------------------------
// Pairing

static void prv_answer(void *data) {
  struct alo_session_output out;
  struct ui_update update = {};
  const bool accept = (data != nullptr);

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_alo.session.step == ALO_PAIR_WAIT_WEARER) {
    if (!accept && s_alo.declines < UINT8_MAX) {
      s_alo.declines++;
    }
    alo_session_answer(&s_alo.session, accept && !alo_is_locked(), &out);
    update = prv_handle_output(&out);
  }
  pbl_mutex_unlock(&s_lock);
  prv_update_ui(&update);
}

void alo_answer_pairing(bool accept) {
  pbl_sys_work_call(prv_answer, (void *)(uintptr_t)accept);
}

static void prv_prompt_timeout(struct pbl_work *work) {
  struct alo_session_output out;
  struct ui_update update = {};

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_alo.session.step != ALO_PAIR_IDLE) {
    alo_session_abort_pairing(&s_alo.session, ALO_PAIR_ABORT_TIMEOUT, &out);
    update = prv_handle_output(&out);
  }
  pbl_mutex_unlock(&s_lock);
  prv_update_ui(&update);
}

void alo_invite_pairing(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_alo.declines = 0;
  pbl_mutex_unlock(&s_lock);
}

enum alo_error alo_unpair(void) {
  if (alo_is_locked()) {
    return ALO_ERR_LOCKED; // It would be a way around the lock.
  }
  alo_record_stop(ALO_RECORD_REASON_USER);
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_alo.send |= SEND_UNPAIR;
  (void)prv_send_pending();
  prv_forget();
  pbl_mutex_unlock(&s_lock);
  prv_changed();
  return ALO_OK;
}

// -------------------------------------------------------------------------------------------------
// State

void alo_init(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const enum alo_store_result result = alo_store_load(&s_alo.store);
  if (result == ALO_STORE_UNREADABLE) {
    PBL_LOG_ERR("The alo state cannot be read: locked");
    s_alo.store.locked = 1;
    s_alo.store.ghost = 1;
  }
  s_alo.store.version = ALO_STORE_VERSION;
  s_alo.num_events = s_alo.store.paired ? alo_store_load_events(s_alo.events) : 0;
  atomic_store(&s_ghost, s_alo.store.ghost != 0);
  atomic_store(&s_locked, s_alo.store.locked != 0);

  const bool welcome = !s_alo.store.welcomed && result == ALO_STORE_EMPTY;
  if (welcome) {
    s_alo.store.welcomed = 1;
    (void)alo_store_save(&s_alo.store);
  }
  pbl_mutex_unlock(&s_lock);

#ifdef CONFIG_SERVICE_ALO_WELCOME
  if (welcome) {
    main_work_call(alo_ui_show_welcome, nullptr);
  }
#endif
  prv_changed();
}

bool alo_is_paired(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool paired = s_alo.store.paired != 0;
  pbl_mutex_unlock(&s_lock);
  return paired;
}

bool alo_is_connected(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool connected = s_alo.session.open;
  pbl_mutex_unlock(&s_lock);
  return connected;
}

uint16_t alo_get_phone_state(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const uint16_t state = (s_alo.session.open && !alo_is_locked()) ? s_alo.phone_state : 0;
  pbl_mutex_unlock(&s_lock);
  return state;
}

bool alo_get_enso(struct alo_enso *enso) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_alo.has_enso && pbl_uptime_ms() >= s_alo.enso_until_ms) {
    s_alo.has_enso = false;
    alo_crypto_wipe(&s_alo.enso, sizeof(s_alo.enso));
  }
  const bool show =
      s_alo.has_enso && !alo_is_locked() && s_alo.enso.day == time_util_get_day(pbl_realtime());
  if (show) {
    *enso = s_alo.enso;
  }
  pbl_mutex_unlock(&s_lock);
  return show;
}

bool alo_watchface_mic_is_enabled(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool enabled = s_alo.store.watchface_mic != 0;
  pbl_mutex_unlock(&s_lock);
  return enabled && alo_allows_recording();
}

void alo_watchface_mic_set_enabled(bool enabled) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_alo.store.watchface_mic = enabled ? 1 : 0;
  if (!alo_store_save(&s_alo.store)) {
    s_alo.store.watchface_mic = 0;
  }
  pbl_mutex_unlock(&s_lock);
  prv_changed();
}

bool alo__services_are_news(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool news = s_alo.store.gatt_revision != GATT_REVISION;
  pbl_mutex_unlock(&s_lock);
  return news;
}

void alo__services_were_told(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_alo.store.gatt_revision = GATT_REVISION;
  (void)alo_store_save(&s_alo.store);
  pbl_mutex_unlock(&s_lock);
}

void alo__fill_info(struct alo_info *info) {
  *info = (struct alo_info){
#if defined(CONFIG_PLATFORM_GABBRO)
    .board = ALO_BOARD_GABBRO,
#elif defined(CONFIG_PLATFORM_EMERY)
    .board = ALO_BOARD_EMERY,
#endif
    .hw_platform = TINTIN_METADATA.hw_platform,
    .features =
#ifdef CONFIG_TOUCH
        ALO_FEATURE_TOUCH |
#endif
#ifdef CONFIG_MIC
        ALO_FEATURE_MIC |
#endif
#ifdef CONFIG_SPEAKER
        ALO_FEATURE_SPEAKER |
#endif
#ifdef CONFIG_SERVICE_HRM
        ALO_FEATURE_HRM |
#endif
#ifdef CONFIG_PLATFORM_COLOR
        ALO_FEATURE_COLOR |
#endif
#ifdef CONFIG_PLATFORM_ROUND
        ALO_FEATURE_ROUND |
#endif
        0,
    .os_version = {ALO_OS_VERSION_MAJOR, ALO_OS_VERSION_MINOR, ALO_OS_VERSION_PATCH},
  };
  strncpy(info->fw_version, TINTIN_METADATA.version_tag, sizeof(info->fw_version) - 1);

  // Not whether it is locked: other apps on the phone can read this.
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_alo.store.paired) {
    info->state = ALO_INFO_PAIRED;
  } else if (!alo_is_locked() && s_alo.declines < MAX_DECLINES) {
    info->state = ALO_INFO_CAN_PAIR;
  }
  pbl_mutex_unlock(&s_lock);
}

#ifdef CONFIG_SERVICE_ALO_TEST_RESET
void alo__test_reset(void) {
  alo_record_stop(ALO_RECORD_REASON_LINK);
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_alo.declines = 0;
  prv_forget();
  pbl_mutex_unlock(&s_lock);
  prv_changed();
}
#endif

uint32_t alo__get_code(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const uint32_t code = s_alo.session.code;
  pbl_mutex_unlock(&s_lock);
  return code;
}

bool alo_can_pair(void) {
  struct alo_info info;

  alo__fill_info(&info);
  return (info.state & ALO_INFO_CAN_PAIR) != 0;
}
