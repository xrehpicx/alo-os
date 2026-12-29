/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include "alo_context.h"
#include "alo_crypto.h"
#include "alo_ink.h"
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
#include <pbl/util/math.h>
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
//! How long after a jot a flick still means it.
#define STRIKE_JOT_MS 5000
//! The phone's time to say that it paused.
#define PAUSE_CONFIRM_MS 8000
//! How long a lost phone's Ambient or meeting still gives a double tap a meaning.
#define CAPTURE_HINT_MS (4 * 60 * 60 * 1000)
//! A pause the watch asks for is asked for again before it runs out.
#define WATCH_PAUSE_RENEW_MS ((ALO_WATCH_PAUSE_MINUTES - 10) * 60 * 1000)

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
  SEND_AMBIENT_STATE = 1 << 5,
  SEND_OFF_THE_RECORD = 1 << 6,
  SEND_WATCH_PAUSE = 1 << 7,
  SEND_UNPAIR = 1 << 8,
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
  uint16_t send;
  uint8_t told_battery; //!< Percent, in the last status that was sent.
  uint8_t declines;
  bool unsaved; //!< The state on flash is behind: it is tried again.
  uint16_t phone_state;
  bool has_enso;
  struct alo_enso enso;
  uint64_t enso_until_ms;
  enum record_phase phase;
  uint16_t last_stream_id;
  uint16_t stream_id;
  struct alo_record_state record_state;
  struct alo_record_state ambient_state;
  uint8_t jot_source;
  uint64_t jot_started_ms; //!< 0 once it was struck.
  uint64_t jot_ended_ms;
  // What the watch knows of the day, all of it in memory only.
  struct alo_context context;
  struct alo_ink_well ink;
  struct {
    uint64_t until_ms;
    char text[ALO_LINE_MAX_LEN + 1];
  } lines[ALO_NUM_LINES];
  struct alo_presence presence;
  // Ambient or a meeting, as the phone last said, also a while after the connection was lost.
  uint16_t capture_hint;
  uint64_t capture_hint_until_ms;
  // Off the record
  uint64_t off_until_ms; //!< The watch does not listen until then, whatever the phone says.
  uint8_t off_source;
  bool off_waiting;        //!< For the phone to confirm.
  uint64_t watch_pause_ms; //!< When the watch last asked for a pause by itself, 0 for none.
} s_alo;

//! Read by every microphone client and by touch, from any task and also before alo_init().
static atomic_bool s_locked = true;
static atomic_bool s_ghost = true;
//! Whether the recording bar is due. Read for each frame that goes to the display.
static atomic_bool s_recording;

static void prv_send_work(struct pbl_work *work);
static void prv_prompt_timeout(struct pbl_work *work);
static void prv_indicator_timeout(struct pbl_work *work);
static void prv_pause_timeout(struct pbl_work *work);
static PBL_DELAYED_WORK_DEFINE(s_pause_work, prv_pause_timeout);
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

static struct alo_context_gate prv_context_gate(void) {
  return (struct alo_context_gate){
    .session_v2 = alo_session_is_v2(&s_alo.session),
    .phone_state = s_alo.phone_state,
    .locked = s_locked,
    .ghost = s_ghost,
  };
}

static bool prv_send_sealed(uint8_t opcode, const void *payload, size_t len) {
  uint8_t frame[ALO_FRAME_MAX];

  if (!s_alo.session.open || len > ALO_PLAIN_MAX - 1) {
    return true; // Nobody to send it to.
  }
  frame[ALO_SEALED_HEADER_LEN] = opcode;
  if (len > 0) {
    memcpy(&frame[ALO_SEALED_HEADER_LEN + 1], payload, len);
  }
  const size_t frame_len = alo_session_seal(&s_alo.session, ALO_CHANNEL_CONTROL, frame, 1 + len);
  return frame_len == 0 || alo_gatt_notify(ALO_CHANNEL_CONTROL, frame, frame_len) != -ENOMEM;
}

//! Whether text is safe on it: with its wearer, or on the charger. s_lock is held.
static bool prv_takes_lines(void) {
  return (s_alo.presence.worn || s_alo.presence.charging) && !s_locked &&
         alo_session_is_v2(&s_alo.session);
}

static bool prv_send_status(void) {
  uint8_t payload[ALO_STATUS_LEN];
  const BatteryChargeState battery = battery_get_charge_state();
  const struct alo_context_gate gate = prv_context_gate();
  const struct alo_status status = {
    .flags = (uint16_t)((s_locked ? ALO_STATUS_LOCKED : 0) | (s_ghost ? ALO_STATUS_GHOST : 0) |
                        (s_alo.phase == RECORD_RUNNING ? ALO_STATUS_RECORDING : 0) |
                        (battery.is_charging || s_alo.presence.charging ? ALO_STATUS_CHARGING : 0) |
                        (do_not_disturb_is_active() ? ALO_STATUS_QUIET : 0) |
                        (s_alo.session.version < ALO_PROTO_NEWEST ? ALO_STATUS_NEWER : 0) |
                        (prv_takes_lines() ? ALO_STATUS_TAKES_LINES : 0)),
    .battery_percent = battery.charge_percent,
    .pending_events = s_alo.num_events,
    .lock_epoch = s_alo.store.lock_epoch,
    .stream_id = (s_alo.phase == RECORD_RUNNING) ? s_alo.stream_id : 0,
    .utc_ms = pbl_realtime_ms(),
    .mono_ms = pbl_uptime_ms(),
    // What the body does is part of the context, and as private.
    .body = alo_context_may_flow(&gate) ? (uint8_t)s_alo.presence.body : ALO_BODY_UNKNOWN,
    .listening = (uint8_t)alo_listen_state(),
  };

  const bool sent = prv_send_sealed(ALO_OP_STATUS, payload,
                                    alo_wire_put_status(payload, s_alo.session.version, &status));
  if (sent) {
    s_alo.told_battery = battery.charge_percent;
  }
  return sent;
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

static bool prv_send_record_state(const struct alo_record_state *state) {
  uint8_t payload[ALO_RECORD_STATE_LEN];

  return prv_send_sealed(ALO_OP_RECORD_STATE, payload,
                         alo_wire_put_record_state(payload, s_alo.session.version, state));
}

static bool prv_send_pause(uint16_t minutes, enum alo_event_source source) {
  uint8_t payload[ALO_OFF_THE_RECORD_LEN];

  if (!alo_session_is_v2(&s_alo.session)) {
    return true; // Version 1 has no word for it.
  }
  return prv_send_sealed(ALO_OP_OFF_THE_RECORD, payload,
                         alo_wire_put_off_the_record(payload, minutes, source));
}

static bool prv_send_flag(uint16_t flag) {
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
      return prv_send_record_state(&s_alo.record_state);
    case SEND_AMBIENT_STATE:
      return prv_send_record_state(&s_alo.ambient_state);
    case SEND_OFF_THE_RECORD:
      return prv_send_pause(ALO_OFF_THE_RECORD_MINUTES, (enum alo_event_source)s_alo.off_source);
    case SEND_WATCH_PAUSE:
      return prv_send_pause(s_alo.watch_pause_ms != 0 ? ALO_WATCH_PAUSE_MINUTES : 0,
                            ALO_SOURCE_WATCH);
    case SEND_UNPAIR:
      return prv_send_sealed(ALO_OP_UNPAIR, nullptr, 0);
    default:
      return true;
  }
}

static bool prv_send_context(void) {
  uint8_t payload[ALO_CONTEXT_LEN];

  for (;;) {
    // Looked at again for each: it may have been locked since it was kept.
    const struct alo_context_gate gate = prv_context_gate();
    const size_t len = alo_context_peek(&s_alo.context, &gate, payload);
    if (len == 0) {
      return true;
    }
    const bool sent = prv_send_sealed(ALO_OP_CONTEXT, payload, len);
    alo_crypto_wipe(payload, sizeof(payload));
    if (!sent) {
      return false;
    }
    alo_context_pop(&s_alo.context);
  }
}

//! @return false if something is left for later.
static bool prv_send_pending(void) {
  for (uint16_t flag = SEND_STATUS; flag <= SEND_UNPAIR; flag <<= 1) {
    if ((s_alo.send & flag) != 0) {
      if (!prv_send_flag(flag)) {
        return false;
      }
      s_alo.send &= (uint16_t)~flag;
    }
  }
  if (!s_alo.session.open) {
    return true;
  }
  for (uint8_t i = 0; i < s_alo.num_events; i++) {
    if ((s_alo.events_sent & (1U << i)) == 0) {
      uint8_t payload[ALO_EVENT_MAX_LEN];
      const size_t len = alo_wire_put_event(payload, s_alo.session.version, &s_alo.events[i]);
      if (!prv_send_sealed(s_alo.events[i].opcode, payload, len)) {
        return false;
      }
      s_alo.events_sent |= (uint16_t)(1U << i);
    }
  }
  return prv_send_context();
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
  alo_crypto_wipe(&s_alo.ink, sizeof(s_alo.ink));
  alo_crypto_wipe(s_alo.lines, sizeof(s_alo.lines));
  alo_context_wipe(&s_alo.context);
  s_alo.phone_state = 0;
  s_alo.capture_hint = 0;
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
  alo_listen_halt(reason);
  alo_signals_wipe();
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
  alo_sense_update();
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
    alo_context_wipe(&s_alo.context);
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
  alo_listen_update();
  alo_sense_update();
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
  uint32_t audio_seq = alo_audio_next_seq();
  uint16_t ambient_id = 0;
  uint32_t ambient_seq = 0;
  const bool hears = alo_listen_position(&ambient_id, &ambient_seq);

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (!s_alo.store.paired) {
    pbl_mutex_unlock(&s_lock);
    return ALO_ERR_NOT_PAIRED;
  }
  prv_make_room();
  const bool recording = (s_alo.phase == RECORD_RUNNING);
  if (!recording) {
    audio_seq = ambient_seq;
  }
  s_alo.events[s_alo.num_events] = (struct alo_event){
    .opcode = opcode,
    .source = (uint8_t)source,
    .flags = s_alo.session.open ? 0 : ALO_EVENT_LATE,
    .stream_id = recording ? s_alo.stream_id : ambient_id,
    .window_s = window_s,
    .id = s_alo.store.next_event_id++,
    .audio_seq = (recording || hears) ? audio_seq : 0,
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

//! Jots and what Ambient hears count together. s_lock is held.
static uint16_t prv_next_stream_id(void) {
  s_alo.last_stream_id = (s_alo.last_stream_id == UINT16_MAX) ? 1 : s_alo.last_stream_id + 1;
  return s_alo.last_stream_id;
}

static enum alo_error prv_record_start(enum alo_event_source source) {
  enum alo_error error = ALO_OK;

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
    s_alo.stream_id = prv_next_stream_id();
    s_alo.jot_source = (uint8_t)source;
    s_alo.jot_started_ms = 0;
  }
  pbl_mutex_unlock(&s_lock);

  if (error == ALO_OK) {
    pbl_delayed_work_reschedule(&pbl_sys_workq, &s_indicator_work, PBL_MSEC(INDICATOR_TIMEOUT_MS));
    main_work_call(alo_ui_recording_changed, nullptr);
    prv_changed();
  }
  return error;
}

enum alo_error alo_record_start(enum alo_event_source source) {
#ifdef CONFIG_TOUCH
  if (source == ALO_SOURCE_TOUCH && !touch_session_is_engaged()) {
    return ALO_ERR_NOT_ENGAGED;
  }
#endif
  return prv_record_start(source);
}

enum alo_error alo__record_start_raised(void) {
  // The arm that was just raised is what the wearer did.
  return alo_raise_is_enabled() ? prv_record_start(ALO_SOURCE_RAISE) : ALO_ERR_NOT_ENGAGED;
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
  // There is one microphone, and Ambient gives it up. No recording without its click.
  alo_listen_halt(ALO_RECORD_REASON_DISARMED);
  if (!alo_feel(ALO_FEEL_RECORDING) || !alo_audio_start(stream_id, &state)) {
    alo_record_stop(ALO_RECORD_REASON_INTERRUPTED);
    return;
  }

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool still_wanted = (s_alo.phase == RECORD_WAIT_INDICATOR) &&
                            (s_alo.stream_id == stream_id) && alo_allows_recording();
  if (still_wanted) {
    s_alo.phase = RECORD_RUNNING;
    s_alo.jot_started_ms = pbl_uptime_ms();
    state.kind = ALO_RECORD_JOT;
    state.source = s_alo.jot_source;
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
  alo_sense_recording_changed();
  prv_changed();
}

void alo_indicator_on_screen(enum alo_indicator which) {
  if (which != ALO_INDICATOR_BAR) {
    alo_listen_on_screen();
    return;
  }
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
    s_alo.jot_ended_ms = pbl_uptime_ms();
    s_alo.send |= SEND_RECORD_STATE;
    pbl_mutex_unlock(&s_lock);
    prv_schedule_send(0);
  }
  // Only now: the bar outlasts the microphone. Another recording may have started meanwhile.
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  atomic_store(&s_recording, s_alo.phase != RECORD_IDLE);
  pbl_mutex_unlock(&s_lock);
  main_work_call(alo_ui_recording_changed, nullptr);
  alo_sense_recording_changed();
  alo_listen_update();
  prv_changed();
}

bool alo__strike_jot(void) {
  const uint64_t now_ms = pbl_uptime_ms();

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool running = (s_alo.phase != RECORD_IDLE);
  const uint64_t started_ms = s_alo.jot_started_ms;
  const bool recent = started_ms != 0 && (running || now_ms - s_alo.jot_ended_ms <= STRIKE_JOT_MS);
  s_alo.jot_started_ms = 0; // Once.
  pbl_mutex_unlock(&s_lock);

  if (running) {
    alo_record_stop(ALO_RECORD_REASON_STRUCK);
  }
  if (!recent) {
    return running; // Not a sample of it was taken.
  }
  // Exactly as far back as the jot goes, rounded up.
  const uint64_t window_s = ((now_ms - started_ms) / 1000U) + 1U;
  (void)prv_add_event(ALO_OP_STRIKE_THAT, ALO_SOURCE_FLICK,
                      (uint16_t)PBL_MIN(window_s, UINT16_MAX));
  return true;
}

size_t alo__seal_audio(const uint8_t *packet, size_t len, uint8_t *frame) {
  size_t frame_len = 0;

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (len <= ALO_PLAIN_MAX && alo_allows_recording()) {
    memcpy(&frame[ALO_SEALED_HEADER_LEN], packet, len);
    frame_len = alo_session_seal(&s_alo.session, ALO_CHANNEL_AUDIO, frame, len);
  }
  pbl_mutex_unlock(&s_lock);
  if (frame_len == 0) {
    alo_crypto_wipe(frame, ALO_FRAME_MAX);
  }
  return frame_len;
}

int alo__send_audio(const uint8_t *packet, size_t len) {
  uint8_t frame[ALO_FRAME_MAX];
  const size_t frame_len = alo__seal_audio(packet, len, frame);

  return (frame_len > 0) ? alo_gatt_notify(ALO_CHANNEL_AUDIO, frame, frame_len) : 0;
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
// Listening while Ambient is on: alo_listen.c has the microphone

void alo__get_listen_gate(struct alo_listen_gate *gate) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  *gate = (struct alo_listen_gate){
    .session_v2 = alo_session_is_v2(&s_alo.session),
    .phone_state = s_alo.phone_state,
    .locked = alo_is_locked(),
    .ghost = alo_is_ghost(),
    .worn = s_alo.presence.worn,
    .asleep = s_alo.presence.asleep,
    .charging = s_alo.presence.charging,
    .off_the_record = pbl_uptime_ms() < s_alo.off_until_ms,
    .recording = s_alo.phase != RECORD_IDLE,
  };
  pbl_mutex_unlock(&s_lock);
}

uint16_t alo__ambient_started(struct alo_record_state *state) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  state->stream_id = prv_next_stream_id();
  state->kind = ALO_RECORD_AMBIENT;
  state->source = ALO_SOURCE_WATCH;
  s_alo.ambient_state = *state;
  // It goes out before the first of the audio, which comes later from the same queue.
  s_alo.send |= SEND_AMBIENT_STATE | SEND_STATUS;
  (void)prv_send_pending();
  pbl_mutex_unlock(&s_lock);
  alo_signals_speech(ALO_SPEECH_HEARD, true);
  return state->stream_id;
}

void alo__ambient_ended(enum alo_record_reason reason) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_alo.ambient_state.recording = false;
  s_alo.ambient_state.reason = (uint8_t)reason;
  s_alo.ambient_state.utc_ms = pbl_realtime_ms();
  s_alo.ambient_state.mono_ms = pbl_uptime_ms();
  s_alo.send |= SEND_AMBIENT_STATE | SEND_STATUS;
  pbl_mutex_unlock(&s_lock);
  alo_signals_speech(ALO_SPEECH_HEARD, false);
  prv_schedule_send(0);
}

void alo__status_changed(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  // Version 1 only gets it when it asks.
  const bool tell = alo_session_is_v2(&s_alo.session);
  if (tell) {
    s_alo.send |= SEND_STATUS;
  }
  pbl_mutex_unlock(&s_lock);
  if (tell) {
    prv_schedule_send(0);
  }
}

void alo__battery_changed(void) {
  const uint8_t percent = battery_get_charge_state().charge_percent;

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool news = s_alo.session.open && percent != s_alo.told_battery;
  pbl_mutex_unlock(&s_lock);
  if (news) {
    alo__status_changed();
  }
}

// -------------------------------------------------------------------------------------------------
// Off the record

//! Whether Ambient or a meeting is on, as far as the watch knows. s_lock is held.
static bool prv_captures(void) {
  if (!s_alo.session.open) {
    return s_alo.capture_hint != 0 && pbl_uptime_ms() < s_alo.capture_hint_until_ms;
  }
  return (s_alo.phone_state & (ALO_PHONE_AMBIENT | ALO_PHONE_MEETING)) != 0;
}

enum alo_error alo_off_the_record(enum alo_event_source source) {
  enum alo_error error = ALO_OK;

  if (alo_is_locked()) {
    return ALO_ERR_LOCKED;
  }
  if (alo_is_ghost()) {
    return ALO_ERR_GHOST;
  }
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (!prv_captures()) {
    error = ALO_ERR_NOTHING;
  } else {
    // This much is the watch's own to do, and does not wait for anybody.
    s_alo.off_until_ms = pbl_uptime_ms() + (ALO_OFF_THE_RECORD_MINUTES * 60U * 1000U);
    if (!s_alo.session.open) {
      error = ALO_ERR_NOT_CONNECTED;
    } else if (!alo_session_is_v2(&s_alo.session)) {
      error = ALO_ERR_OLD_APP;
    } else {
      s_alo.off_source = (uint8_t)source;
      s_alo.off_waiting = (s_alo.phone_state & ALO_PHONE_PAUSED) == 0;
      s_alo.send |= SEND_OFF_THE_RECORD;
    }
  }
  pbl_mutex_unlock(&s_lock);
  if (error == ALO_ERR_NOTHING) {
    return error;
  }
  alo_listen_halt(ALO_RECORD_REASON_DISARMED);
  alo_record_stop(ALO_RECORD_REASON_USER);
  if (error == ALO_OK) {
    pbl_delayed_work_reschedule(&pbl_sys_workq, &s_pause_work, PBL_MSEC(PAUSE_CONFIRM_MS));
    prv_schedule_send(0);
  }
  alo_listen_update();
  prv_changed();
  return error;
}

static void prv_pause_timeout(struct pbl_work *work) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool unanswered = s_alo.off_waiting;
  s_alo.off_waiting = false;
  pbl_mutex_unlock(&s_lock);
  if (unanswered) {
    // Never "Paused" without the phone's word: it may well be listening.
    (void)alo_feel(ALO_FEEL_UNDONE);
    main_work_call(alo_ui_show_note, (void *)(uintptr_t)ALO_NOTE_NOT_PAUSED);
  }
}

//! What the phone says of itself. s_lock is held. @return Whether it just confirmed a pause.
static bool prv_set_phone_state(uint16_t state) {
  const uint16_t before = s_alo.phone_state;
  const bool paused = (state & ALO_PHONE_PAUSED) != 0;
  const bool confirmed = paused && s_alo.off_waiting;

  s_alo.phone_state = state;
  s_alo.capture_hint = state & (ALO_PHONE_AMBIENT | ALO_PHONE_MEETING);
  if (paused) {
    s_alo.off_waiting = false;
  } else if ((before & ALO_PHONE_PAUSED) != 0) {
    s_alo.off_until_ms = 0; // The phone resumed.
  }
  const struct alo_context_gate gate = prv_context_gate();
  if (!alo_context_may_flow(&gate)) {
    alo_context_wipe(&s_alo.context);
  }
  // A wearer who sleeps is not recorded, whoever turned Ambient on meanwhile.
  if (s_alo.presence.asleep && (state & ALO_PHONE_AMBIENT) != 0 && !paused &&
      s_alo.watch_pause_ms == 0) {
    s_alo.watch_pause_ms = pbl_uptime_ms();
    s_alo.send |= SEND_WATCH_PAUSE;
  }
  return confirmed;
}

static enum alo_result prv_handle_phone_state(const uint8_t *payload, size_t len) {
  bool confirmed = false;
  enum alo_result result = ALO_RESULT_OK;

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const uint16_t known = alo_session_is_v2(&s_alo.session) ? ALO_PHONE_KNOWN : ALO_PHONE_KNOWN_V1;
  const struct alo_context_gate before = prv_context_gate();
  if (len != 2 || (alo_get_u16(payload) & ~known) != 0) {
    result = ALO_RESULT_INVALID;
  } else if (alo_is_locked()) {
    result = ALO_RESULT_LOCKED;
  } else {
    confirmed = prv_set_phone_state(alo_get_u16(payload));
  }
  const struct alo_context_gate after = prv_context_gate();
  const bool meeting = (s_alo.phone_state & ALO_PHONE_MEETING) != 0;
  const uint8_t body = (uint8_t)alo_wire_body(s_alo.presence.body);
  pbl_mutex_unlock(&s_lock);
  if (result != ALO_RESULT_OK) {
    return result;
  }
  if (confirmed) {
    pbl_delayed_work_cancel(&s_pause_work);
    (void)alo_feel(ALO_FEEL_PAUSED);
    main_work_call(alo_ui_show_note, (void *)(uintptr_t)ALO_NOTE_PAUSED);
  }
  if (alo_context_may_flow(&after) && !alo_context_may_flow(&before)) {
    // From now on, and starting with how things are: nothing of before.
    const uint8_t tlv[] = {ALO_CONTEXT_BODY, 1, body};
    alo__add_context(tlv, sizeof(tlv));
    alo_signals_ambient_on();
  }
  alo_signals_speech(ALO_SPEECH_MEETING, meeting);
  alo_listen_update();
  alo_sense_update();
  return result;
}

// -------------------------------------------------------------------------------------------------
// What the watch notices by itself

bool alo__context_may_flow(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const struct alo_context_gate gate = prv_context_gate();
  pbl_mutex_unlock(&s_lock);
  return alo_context_may_flow(&gate);
}

void alo__add_context(const uint8_t *tlv, size_t len) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const struct alo_context_gate gate = prv_context_gate();
  const bool added = alo_context_add(&s_alo.context, &gate, pbl_realtime_ms(), tlv, len);
  pbl_mutex_unlock(&s_lock);
  if (added) {
    prv_schedule_send(0);
  }
}

//! Asks for a pause while the wearer sleeps, and never says that this is why. s_lock is held.
static void prv_follow_sleep(bool asleep) {
  const uint64_t now_ms = pbl_uptime_ms();

  if (!alo_session_is_v2(&s_alo.session)) {
    s_alo.watch_pause_ms = 0;
  } else if (!asleep) {
    if (s_alo.watch_pause_ms != 0) {
      s_alo.watch_pause_ms = 0;
      s_alo.send |= SEND_WATCH_PAUSE;
    }
  } else if ((s_alo.phone_state & ALO_PHONE_AMBIENT) != 0 &&
             (s_alo.watch_pause_ms == 0 || now_ms - s_alo.watch_pause_ms >= WATCH_PAUSE_RENEW_MS)) {
    s_alo.watch_pause_ms = now_ms;
    s_alo.send |= SEND_WATCH_PAUSE;
  }
}

void alo__set_presence(const struct alo_presence *presence) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const struct alo_presence before = s_alo.presence;
  const bool body = alo_wire_body(before.body) != alo_wire_body(presence->body);
  // Also off the charger, until something shows a wrist.
  const bool taken_off = (before.worn || before.charging) && !presence->worn && !presence->charging;
  const bool took_lines = prv_takes_lines();
  s_alo.presence = *presence;
  const bool lines_changed = took_lines != prv_takes_lines();
  prv_follow_sleep(presence->asleep);
  if (taken_off) {
    // Whoever picks it up reads nothing.
    alo_crypto_wipe(s_alo.lines, sizeof(s_alo.lines));
    alo_context_wipe(&s_alo.context);
  }
  const bool send = s_alo.send != 0;
  pbl_mutex_unlock(&s_lock);

  if (taken_off) {
    alo_listen_halt(ALO_RECORD_REASON_DISARMED);
  }
  if (body && !presence->asleep) {
    const uint8_t tlv[] = {ALO_CONTEXT_BODY, 1, (uint8_t)presence->body};
    alo__add_context(tlv, sizeof(tlv));
  }
  if (before.charging != presence->charging || lines_changed) {
    alo__status_changed();
  }
  if (send) {
    prv_schedule_send(0);
  }
  alo_listen_update();
  if (body || before.worn != presence->worn) {
    prv_changed();
  }
}

void alo__add_ink(uint32_t day, uint16_t minute, enum alo_body body, uint32_t lux) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_alo.store.paired && !alo_is_locked()) {
    alo_ink_add(&s_alo.ink, day, minute, body, lux);
  }
  pbl_mutex_unlock(&s_lock);
}

bool alo_get_ink(struct alo_ink *ink) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool show = !alo_is_locked() && s_alo.ink.ink.day != 0 &&
                    s_alo.ink.ink.day == time_util_get_day(pbl_realtime());
  if (show) {
    *ink = s_alo.ink.ink;
  }
  pbl_mutex_unlock(&s_lock);
  return show;
}

static enum alo_result prv_set_line(const uint8_t *payload, size_t len) {
  struct alo_line line;

  if (!alo_session_is_v2(&s_alo.session)) {
    return ALO_RESULT_UNSUPPORTED;
  }
  if (!alo_wire_get_line(payload, len, &line)) {
    return ALO_RESULT_INVALID;
  }
  if (alo_is_locked()) {
    return ALO_RESULT_LOCKED;
  }
  // On the nightstand it is on the charger. Anywhere else, someone has to wear it.
  if (line.text[0] != '\0' && !prv_takes_lines()) {
    return ALO_RESULT_NOT_WORN;
  }
  memcpy(s_alo.lines[line.page].text, line.text, sizeof(line.text));
  s_alo.lines[line.page].until_ms = pbl_uptime_ms() + ((uint64_t)line.ttl_min * 60U * 1000U);
  return ALO_RESULT_OK;
}

bool alo_get_line(enum alo_line_page page, char text[ALO_LINE_MAX_LEN + 1]) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (pbl_uptime_ms() >= s_alo.lines[page].until_ms) {
    alo_crypto_wipe(&s_alo.lines[page], sizeof(s_alo.lines[page]));
  }
  const bool show = !alo_is_locked() && s_alo.lines[page].text[0] != '\0';
  if (show) {
    memcpy(text, s_alo.lines[page].text, sizeof(s_alo.lines[page].text));
  }
  pbl_mutex_unlock(&s_lock);
  return show;
}

bool alo_captures(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool captures = prv_captures() || s_alo.phase == RECORD_RUNNING;
  pbl_mutex_unlock(&s_lock);
  return captures && !alo_is_locked() && !alo_is_ghost();
}

bool alo_raise_is_enabled(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool enabled = s_alo.store.paired && s_alo.store.raise_off == 0;
  pbl_mutex_unlock(&s_lock);
  return enabled;
}

void alo_raise_set_enabled(bool enabled) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_alo.store.raise_off = enabled ? 0 : 1;
  (void)prv_save();
  pbl_mutex_unlock(&s_lock);
  alo_sense_update();
  prv_changed();
}

// -------------------------------------------------------------------------------------------------
// What the app sends

static void prv_play_haptic(const struct alo_haptic *haptic) {
  if (!haptic->urgent && alo_softens_alerts()) {
    (void)alo_feel(ALO_FEEL_SOFT);
    return;
  }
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
    case ALO_OP_UNLOCK:
      return (len == 4) ? prv_unlock(alo_get_u32(payload)) : ALO_RESULT_INVALID;
    case ALO_OP_EVENT_ACK:
      if (len != 4) {
        return ALO_RESULT_INVALID;
      }
      prv_ack_event(alo_get_u32(payload));
      return ALO_RESULT_OK;
    case ALO_OP_HAPTIC_ALERT:
      if (!alo_wire_get_haptic(payload, len, s_alo.session.version, &haptic)) {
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
    case ALO_OP_NIGHTSTAND:
      return prv_set_line(payload, len);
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

  // These start or stop the microphone, which must not happen with s_lock held.
  switch (opcode) {
    case ALO_OP_LOCK:
      result = (prv_lock(false /* from_watch */) == ALO_OK) ? ALO_RESULT_OK : ALO_RESULT_FAILED;
      break;
    case ALO_OP_GHOST_MODE:
      result = (len == 5 && payload[0] <= 1)
                   ? prv_set_ghost(payload[0] == 1, alo_get_u32(&payload[1]), false)
                   : ALO_RESULT_INVALID;
      break;
    case ALO_OP_PHONE_STATE:
      result = prv_handle_phone_state(payload, len);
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
      alo_listen_halt(ALO_RECORD_REASON_LINK);
      pbl_mutex_lock(&s_lock, PBL_FOREVER);
      prv_send_result(opcode, ALO_RESULT_OK, counter);
      prv_forget();
      pbl_mutex_unlock(&s_lock);
      alo_signals_wipe();
      alo_listen_update();
      alo_sense_update();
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
    s_alo.watch_pause_ms = 0;
    alo_context_wipe(&s_alo.context);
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
  if (frame[1] == ALO_FRAME_SEALED) {
    pbl_mutex_lock(&s_lock, PBL_FOREVER);
    uint8_t *plain =
        alo_session_open(&s_alo.session, ALO_CHANNEL_CONTROL, frame, len, &plain_len, &counter);
    pbl_mutex_unlock(&s_lock);
    if (plain == nullptr) {
      return ALO_WRITE_NO_SESSION;
    }
    const uint8_t opcode = plain[0];
    prv_handle_command(opcode, &plain[1], plain_len - 1, counter);
    prv_schedule_send(0);
    if (opcode != ALO_OP_STATUS_REQUEST) {
      prv_changed(); // Whoever only asks changes nothing, and has nothing drawn again.
    }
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
    out.reply_len = alo_wire_put_clear(out.reply, sizeof(out.reply), ALO_PROTO_V1,
                                       ALO_OP_PAIR_ABORT, &reason, 1);
  } else if (frame[2] == ALO_OP_AUTH_HELLO && wait) {
    const uint8_t reason = ALO_AUTH_FAIL_WAIT;
    out = (struct alo_session_output){};
    out.reply_len = alo_wire_put_clear(out.reply, sizeof(out.reply),
                                       (frame[0] == ALO_PROTO_V2) ? ALO_PROTO_V2 : ALO_PROTO_V1,
                                       ALO_OP_AUTH_FAIL, &reason, 1);
  } else {
    alo_session_handle_clear(&s_alo.session, frame, len,
                             s_alo.store.paired ? s_alo.store.key : nullptr, alo_is_locked(), &out);
  }
  const enum alo_session_event event = out.event;
  const struct ui_update update = prv_handle_output(&out);
  pbl_mutex_unlock(&s_lock);
  prv_update_ui(&update);
  if (event == ALO_SESSION_OPENED) {
    // A session that took another one's place starts from nothing, listening included.
    alo_listen_halt(ALO_RECORD_REASON_LINK);
  }
  if (event == ALO_SESSION_OPENED || event == ALO_SESSION_PAIRED) {
    alo_listen_update();
    alo_sense_update();
  }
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

void alo__handle_disconnected(bool left_behind) {
  alo_record_stop(ALO_RECORD_REASON_LINK);
  alo_listen_halt(ALO_RECORD_REASON_LINK);
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_alo.session.open) {
    s_alo.capture_hint_until_ms = pbl_uptime_ms() + CAPTURE_HINT_MS;
  }
  s_alo.watch_pause_ms = 0;
  s_alo.off_waiting = false;
  alo_context_wipe(&s_alo.context);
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
  alo_signals_wipe();
  alo_listen_update();
  alo_sense_link(false, left_behind);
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
  alo_listen_halt(ALO_RECORD_REASON_DISARMED);
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_alo.send |= SEND_UNPAIR;
  (void)prv_send_pending();
  prv_forget();
  pbl_mutex_unlock(&s_lock);
  alo_signals_wipe();
  alo_listen_update();
  alo_sense_update();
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
  alo_signals_init();
  alo_touch_init();
  alo_sense_init();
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
#ifdef CONFIG_TOUCH_CST816
        ALO_FEATURE_GLASS |
#endif
#ifdef CONFIG_SENSOR_ACCEL
        ALO_FEATURE_MOTION |
#endif
#ifdef CONFIG_SENSOR_IMU_LSM6DSO_DOUBLE_TAP
        ALO_FEATURE_KNOCK |
#endif
#ifdef CONFIG_SERVICE_ALO_LISTEN
        ALO_FEATURE_LISTEN |
#endif
        (ALO_KNOWS_LIGHT ? ALO_FEATURE_LIGHT : 0),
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
  alo_listen_halt(ALO_RECORD_REASON_LINK);
  alo_signals_wipe();
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_alo.declines = 0;
  s_alo.off_until_ms = 0;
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
