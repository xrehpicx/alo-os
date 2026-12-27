/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! The alo watchface: the time inside the Enso Day, a ring of 48 half hours. On a screen the wearer
//! woke, a tap records or stops, or cuts an answer short, a swipe up marks the moment and a swipe
//! down strikes the last minute.

#include <stdlib.h>
#include <time.h>

#include <pbl/i18n/i18n.h>
#include <pbl/kernel/time.h>
#include <pbl/util/math.h>
#include <pbl/util/trig.h>

#include <pebble/applib/app.h>
#include <pebble/applib/app_malloc.h>
#include <pebble/applib/app_timer.h>
#include <pebble/applib/graphics/fonts.h>
#include <pebble/applib/tick_timer_service.h>
#include <pebble/applib/touch_service.h>
#include <pebble/apps/watch/alo/face.h>
#include <pebble/graphics/draw/circle.h>
#include <pebble/graphics/text/text.h>
#include <pebble/process_state/app_state/app_state.h>
#include <pebble/services/alo/alo.h>
#include <pebble/services/clock.h>
#include <pebble/services/time.h>
#include <pebble/services/vibe_pattern.h>
#include <pebble/ui/app_window_stack.h>
#include <pebble/ui/ui.h>

#define RING_MARGIN 6
#define RING_MAX    18 //!< Thickness of a beat at full level.
#define RING_MIN    2

#define TAP_MAX_MOVE   14
#define TAP_MAX_MS     600
#define SWIPE_MIN_MOVE 45
#define NOTE_MS        2000

typedef struct AloFaceData {
  Window window;
  struct pbl_wire_subscriber alo_subscriber;
  char time_text[8];
  char date_text[16];
  const char *note; //!< What the last gesture did, shown for a moment instead of the date.
  AppTimer *note_timer;
  bool touching;
  int16_t touch_x;
  int16_t touch_y;
  uint64_t touch_ms;
} AloFaceData;

static void prv_mark_dirty(AloFaceData *data) {
  layer_mark_dirty(window_get_root_layer(&data->window));
}

// Drawing
////////////////////////////////////////////////////////////////////////////////////////////////////

static GColor prv_tone_color(uint8_t tone, uint8_t accent) {
  static const uint8_t s_tones[] = {
    GColorLightGrayARGB8,
    GColorVividCeruleanARGB8,
    GColorMediumAquamarineARGB8,
    GColorChromeYellowARGB8,
    GColorSunsetOrangeARGB8,
    GColorLavenderIndigoARGB8,
    GColorShockingPinkARGB8,
    GColorBrightGreenARGB8,
    GColorPastelYellowARGB8,
    GColorPictonBlueARGB8,
    GColorMelonARGB8,
    GColorMintGreenARGB8,
    GColorRichBrilliantLavenderARGB8,
    GColorRajahARGB8,
    GColorCelesteARGB8,
  };

  return (GColor){.argb = (tone == 0) ? accent : s_tones[tone - 1]};
}

static void prv_draw_beat(GContext *ctx, const GRect *ring, int beat, uint16_t thickness,
                          GColor color) {
  // Midnight is at the top. A small gap keeps the beats apart.
  const int32_t step = TRIG_MAX_ANGLE / ALO_ENSO_BEATS;
  const int32_t gap = step / 6;

  graphics_context_set_fill_color(ctx, color);
  graphics_fill_radial(ctx, *ring, GOvalScaleModeFitCircle, thickness, (beat * step) + gap,
                       ((beat + 1) * step) - gap);
}

static void prv_draw_ring(GContext *ctx, const GRect *bounds) {
  const GRect ring = grect_inset_internal(*bounds, RING_MARGIN, RING_MARGIN);
  struct alo_enso enso;

  if (!alo_get_enso(&enso)) {
    return; // Nothing, stale or locked: only the time.
  }
  const int now = time_util_get_minute_of_day(pbl_realtime()) / 30;
  for (int i = 0; i < ALO_ENSO_BEATS; i++) {
    const uint8_t level = enso.beats[i] & 0x0F;
    const uint8_t tone = enso.beats[i] >> 4;

    if (i == now) {
      prv_draw_beat(ctx, &ring, i, RING_MAX, GColorWhite);
    } else if (level == 0) {
      prv_draw_beat(ctx, &ring, i, RING_MIN, GColorDarkGray);
    } else {
      // Style 1 keeps every beat thin, style 2 every beat full.
      const uint16_t thickness = (enso.style == 1) ? 2 * RING_MIN
                                 : (enso.style == 2)
                                     ? RING_MAX
                                     : RING_MIN + (((RING_MAX - RING_MIN) * level) / 15);
      prv_draw_beat(ctx, &ring, i, thickness, prv_tone_color(tone, enso.accent));
    }
  }
}

static const char *prv_line(AloFaceData *data) {
  if (data->note != nullptr) {
    return pbl_i18n_get(data->note, data);
  }
  if (alo_is_locked()) {
    return pbl_i18n_get("Locked", data);
  }
  if (alo_is_ghost()) {
    return pbl_i18n_get("Ghost Mode", data);
  }
  if ((alo_get_phone_state() & ALO_PHONE_ASK) != 0) {
    return pbl_i18n_get("Tap to stop", data);
  }
  return data->date_text;
}

static void prv_update_proc(Layer *layer, GContext *ctx) {
  AloFaceData *data = app_state_get_user_data();
  const GRect bounds = layer->bounds;
  const int16_t middle = bounds.size.h / 2;

  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, &bounds);
  prv_draw_ring(ctx, &bounds);

  // Ghost Mode is hollow: the time is dimmed too.
  graphics_context_set_text_color(ctx, alo_is_ghost() ? GColorLightGray : GColorWhite);
  graphics_draw_text(ctx, data->time_text, fonts_get_system_font(FONT_KEY_LECO_42_NUMBERS),
                     GRect(0, middle - 32, bounds.size.w, 48), GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, nullptr);
  graphics_context_set_text_color(ctx, GColorLightGray);
  graphics_draw_text(ctx, prv_line(data), fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
                     GRect(30, middle + 18, bounds.size.w - 60, 30),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, nullptr);
}

// Gestures
////////////////////////////////////////////////////////////////////////////////////////////////////

static void prv_note_timeout(void *context) {
  AloFaceData *data = context;

  data->note_timer = nullptr;
  data->note = nullptr;
  prv_mark_dirty(data);
}

static void prv_show_note(AloFaceData *data, const char *note) {
  data->note = note;
  if (data->note_timer == nullptr || !app_timer_reschedule(data->note_timer, NOTE_MS)) {
    data->note_timer = app_timer_register(NOTE_MS, prv_note_timeout, data);
  }
  prv_mark_dirty(data);
}

static const char *prv_describe(enum alo_error error, const char *done) {
  switch (error) {
    case ALO_OK:
      return done;
    case ALO_ERR_LOCKED:
      return pbl_i18n_noop("Locked");
    case ALO_ERR_GHOST:
      return pbl_i18n_noop("Ghost Mode");
    case ALO_ERR_NOT_PAIRED:
    case ALO_ERR_NOT_CONNECTED:
      return pbl_i18n_noop("Open alo");
    case ALO_ERR_MIC:
      return pbl_i18n_noop("Mic is busy");
    default:
      return pbl_i18n_noop("Try again");
  }
}

static void prv_feel(VibeEffect effect) {
  (void)vibe_pattern_enqueue_effect(effect, 100);
  vibe_pattern_trigger_start();
}

static void prv_handle_tap(AloFaceData *data) {
  if ((alo_get_phone_state() & ALO_PHONE_ASK) != 0) {
    const enum alo_error error = alo_ask_stop(ALO_SOURCE_TOUCH);

    prv_feel(error == ALO_OK ? VibeEffect_Click : VibeEffect_Tick);
    prv_show_note(data, prv_describe(error, pbl_i18n_noop("Stopped")));
    return;
  }
  if (alo_is_recording()) {
    alo_record_stop(ALO_RECORD_REASON_USER);
    prv_feel(VibeEffect_Thud);
    prv_show_note(data, pbl_i18n_noop("Stopped"));
    return;
  }
  const enum alo_error error = alo_record_start();
  prv_feel(error == ALO_OK ? VibeEffect_Click : VibeEffect_Tick);
  prv_show_note(data, prv_describe(error, pbl_i18n_noop("Recording")));
}

static void prv_handle_swipe(AloFaceData *data, bool up) {
  const enum alo_error error = up ? alo_mark(ALO_SOURCE_TOUCH) : alo_strike_that(ALO_SOURCE_TOUCH);

  prv_feel(error == ALO_OK ? VibeEffect_Click : VibeEffect_Tick);
  prv_show_note(data, prv_describe(error, up ? pbl_i18n_noop("Marked") : pbl_i18n_noop("Struck")));
}

// Only gestures on a screen the wearer woke arrive here, and none while locked.
static void prv_touch_handler(const TouchEvent *event, void *context) {
  AloFaceData *data = context;

  if (event->type == TouchEvent_Touchdown) {
    data->touching = true;
    data->touch_x = event->x;
    data->touch_y = event->y;
    data->touch_ms = pbl_uptime_ms();
    return;
  }
  if (event->type != TouchEvent_Liftoff || !data->touching) {
    return;
  }
  data->touching = false;
  const int16_t dx = event->x - data->touch_x;
  const int16_t dy = event->y - data->touch_y;
  if (abs(dx) <= TAP_MAX_MOVE && abs(dy) <= TAP_MAX_MOVE) {
    if (pbl_uptime_ms() - data->touch_ms <= TAP_MAX_MS) {
      prv_handle_tap(data);
    }
  } else if (abs(dy) >= SWIPE_MIN_MOVE && abs(dy) > 2 * abs(dx)) {
    prv_handle_swipe(data, dy < 0);
  }
}

// App
////////////////////////////////////////////////////////////////////////////////////////////////////

static void prv_update_time(AloFaceData *data, const struct pbl_tm *tick_time) {
  pbl_strftime_r(data->time_text, sizeof(data->time_text), clock_is_24h_style() ? "%H:%M" : "%I:%M",
                 tick_time);
  if (!clock_is_24h_style() && data->time_text[0] == '0') {
    memmove(data->time_text, &data->time_text[1], sizeof(data->time_text) - 1);
  }
  clock_get_date_tm(data->date_text, sizeof(data->date_text), tick_time);
}

static void prv_tick(struct pbl_tm *tick_time, TimeUnits units_changed) {
  AloFaceData *data = app_state_get_user_data();

  prv_update_time(data, tick_time);
  prv_mark_dirty(data);
}

static void prv_alo_changed(void *data, void *context) {
  prv_mark_dirty(context);
}

static void prv_main(void) {
  AloFaceData *data = app_malloc_check(sizeof(*data));
  struct pbl_tm now;

  *data = (AloFaceData){
    .alo_subscriber = {.chan = &alo_chan, .fn = prv_alo_changed, .context = data},
  };
  app_state_set_user_data(data);

  clock_get_time_tm(&now);
  prv_update_time(data, &now);
  window_init(&data->window, WINDOW_NAME("alo face"));
  layer_set_update_proc(window_get_root_layer(&data->window), prv_update_proc);
  app_window_stack_push(&data->window, true /* animated */);

  tick_timer_service_subscribe(MINUTE_UNIT, prv_tick);
  touch_service_subscribe(prv_touch_handler, data);
  pbl_wire_subscribe(&data->alo_subscriber);

  app_event_loop();

  pbl_wire_unsubscribe(&data->alo_subscriber);
  touch_service_unsubscribe();
  tick_timer_service_unsubscribe();
  pbl_i18n_free_all(data);
  app_free(data);
}

const PebbleProcessMd *alo_face_get_app_info(void) {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          // UUID: a1000001-414c-4f4f-5342-4c45000000f0
          .uuid =
              {0xA1, 0x00, 0x00, 0x01, 0x41, 0x4C, 0x4F, 0x4F, 0x53, 0x42, 0x4C, 0x45, 0x00, 0x00,
               0x00, 0xF0},
          .main_func = prv_main,
          .process_type = ProcessTypeWatchface,
        },
    .name = "alo",
  };
  return (const PebbleProcessMd *)&s_app_md;
}
