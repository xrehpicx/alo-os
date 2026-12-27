/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! The glass and the case, from any screen: a double tap or a double knock marks the moment, a palm
//! that rests on the screen for a second takes it off the record. Everything here runs on Main.

#include "alo_guard.h"
#include "alo_private.h"

#include <pbl/kernel/time.h>
#include <pbl/logging/logging.h>

#include <pebble/popups/alo_ui.h>
#include <pebble/process_management/app_manager.h>
#include <pebble/services/touch/touch.h>
#include <pebble/ui/modals/modal_manager.h>

PBL_LOG_MODULE_DECLARE(service_alo, CONFIG_SERVICE_ALO_LOG_LEVEL);

#define SAME_MARK_MS 1000

static struct alo_wet_glass s_glass;
static uint64_t s_palm_ms;
static uint64_t s_mark_ms;

static void prv_show(enum alo_note note) {
  alo_ui_show_note((void *)(uintptr_t)note);
}

void alo__gesture_mark(enum alo_event_source source) {
  // Outside of Ambient and meetings there is nothing to mark, and two taps are just two taps.
  if (!alo_captures()) {
    return;
  }
  // Two taps on the glass shake the case as well: one mark is meant, whoever tells of it first.
  const uint64_t now_ms = pbl_uptime_ms();
  if (s_mark_ms != 0 && now_ms - s_mark_ms < SAME_MARK_MS) {
    return;
  }
  s_mark_ms = now_ms;
  if (alo_mark(source) == ALO_OK) {
    (void)alo_feel(ALO_FEEL_MARKED);
  } else {
    (void)alo_feel(ALO_FEEL_UNDONE);
  }
}

//! An app or a list may want two taps for itself. A watchface does not.
static bool prv_glass_is_free(void) {
  return app_manager_is_watchface_running() &&
         (!modal_manager_get_enabled() ||
          (modal_manager_get_properties() & ModalProperty_Unfocused) != 0);
}

static void prv_palm_lifted(void) {
  if ((alo_get_phone_state() & ALO_PHONE_PAUSED) != 0) {
    // It is already, and the phone said so.
    (void)alo_feel(ALO_FEEL_PAUSED);
    prv_show(ALO_NOTE_PAUSED);
    return;
  }
  const enum alo_error error = alo_off_the_record(ALO_SOURCE_PALM);

  switch (error) {
    case ALO_OK:
      prv_show(ALO_NOTE_PAUSING);
      break;
    case ALO_ERR_NOT_CONNECTED:
      // The watch does not listen any longer. The phone may, and cannot be asked.
      (void)alo_feel(ALO_FEEL_UNDONE);
      prv_show(ALO_NOTE_OPEN_ALO);
      break;
    case ALO_ERR_OLD_APP:
      (void)alo_feel(ALO_FEEL_UNDONE);
      prv_show(ALO_NOTE_UPDATE_ALO);
      break;
    default:
      break; // Nothing is on the record.
  }
}

static void prv_gesture(void *data, void *context) {
  const GestureEvent gesture = gesture_event_unpack(data);
  const uint64_t now_ms = pbl_uptime_ms();
  const bool wet = alo_wet_glass_is_wet(&s_glass, now_ms);

  switch (gesture.type) {
    case GestureEvent_DoubleTap:
      if (!wet && prv_glass_is_free()) {
        alo__gesture_mark(ALO_SOURCE_DOUBLE_TAP);
      }
      break;
    case GestureEvent_Palm:
      if (!wet && alo_is_recording()) {
        // Covering the watch stops an active voice recording right away.
        alo_record_stop(ALO_RECORD_REASON_USER);
        (void)alo_feel(ALO_FEEL_PAUSED);
        prv_show(ALO_NOTE_STOPPED);
        s_palm_ms = 0;
      } else {
        s_palm_ms = wet ? 0 : now_ms;
      }
      break;
    case GestureEvent_PalmRelease:
      if (!wet && alo_palm_is_meant(s_palm_ms, now_ms)) {
        prv_palm_lifted();
      }
      s_palm_ms = 0;
      break;
    default:
      break;
  }
  if (wet) {
    PBL_LOG_DBG("Wet glass: gesture %d ignored", (int)gesture.type);
  }
}

static void prv_touch(void *data, void *context) {
  const TouchEvent touch = touch_event_unpack(data);

  alo_wet_glass_touch(&s_glass, touch.type != TouchEvent_Liftoff, touch.x, touch.y,
                      pbl_uptime_ms());
}

void alo_touch_init(void) {
  static struct pbl_wire_subscriber s_touch = {.chan = &touch_raw_chan, .fn = prv_touch};
  static struct pbl_wire_subscriber s_gesture = {.chan = &touch_gesture_chan, .fn = prv_gesture};

  pbl_wire_subscribe(&s_touch);
  pbl_wire_subscribe(&s_gesture);
}
