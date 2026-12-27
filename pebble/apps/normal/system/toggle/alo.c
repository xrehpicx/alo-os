/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! What alo does from any watchface, for Quick Launch: hold a button, and it is done.

#ifdef CONFIG_SERVICE_ALO

#include <stdio.h>

#include <pbl/i18n/i18n.h>
#include <pbl/kernel/time.h>

#include <pebble/applib/app.h>
#include <pebble/applib/app_exit_reason.h>
#include <pebble/applib/app_malloc.h>
#include <pebble/applib/graphics/fonts.h>
#include <pebble/applib/tick_timer_service.h>
#include <pebble/graphics/draw/graphics.h>
#include <pebble/graphics/fonts/fonts.h>
#include <pebble/graphics/text/text.h>
#include <pebble/graphics/ui/window_private.h>
#include <pebble/popups/alo_ui.h>
#include <pebble/process_management/pebble_process_md.h>
#include <pebble/process_state/app_state/app_state.h>
#include <pebble/services/alo/alo.h>
#include <pebble/ui/app_window_stack.h>
#include <pebble/ui/dialogs/simple_dialog.h>
#include <pebble/ui/ui.h>
#include <resource/resource_ids.auto.h>

#define DIALOG_MS 1200

typedef struct AloRecordAppData {
  Window window;
  struct pbl_wire_subscriber alo_subscriber;
  uint64_t started_ms;
  char elapsed_text[16];
  bool stopped_by_user;
} AloRecordAppData;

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
      return pbl_i18n_noop("Open alo on iPhone");
    case ALO_ERR_MIC:
      return pbl_i18n_noop("Mic is busy");
    case ALO_ERR_OLD_APP:
      return pbl_i18n_noop("Update alo on iPhone");
    default:
      return pbl_i18n_noop("Try again");
  }
}

static void prv_finish(enum alo_error error, const char *done) {
  SimpleDialog *simple_dialog = simple_dialog_create(WINDOW_NAME("alo action"));
  Dialog *dialog = simple_dialog_get_dialog(simple_dialog);

  if (error != ALO_OK) {
    (void)alo_feel(ALO_FEEL_UNDONE);
  }
  dialog_set_text(dialog, pbl_i18n_get(prv_describe(error, done), dialog));
  dialog_set_icon(dialog, error == ALO_OK ? RESOURCE_ID_GENERIC_CONFIRMATION_LARGE
                                          : RESOURCE_ID_GENERIC_WARNING_LARGE);
  dialog_set_timeout(dialog, DIALOG_MS);
  pbl_i18n_free_all(dialog);
  // Back to the watchface, not to the launcher.
  app_exit_reason_set(APP_EXIT_ACTION_PERFORMED_SUCCESSFULLY);
  app_simple_dialog_push(simple_dialog);
  app_event_loop();
}

static void prv_format_elapsed(AloRecordAppData *data) {
  const uint64_t now_ms = pbl_uptime_ms();
  const uint32_t seconds =
      (now_ms >= data->started_ms) ? (uint32_t)((now_ms - data->started_ms) / 1000U) : 0U;
  snprintf(data->elapsed_text, sizeof(data->elapsed_text), "%u:%02u",
           (unsigned int)(seconds / 60U), (unsigned int)(seconds % 60U));
}

static void prv_record_update_proc(Layer *layer, GContext *ctx) {
  AloRecordAppData *data = app_state_get_user_data();
  const GRect bounds = layer->bounds;
  const int16_t middle = bounds.size.h / 2;
  const int16_t margin = PBL_IF_ROUND_ELSE(28, 14);
  const int16_t width = bounds.size.w - (2 * margin);

  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, &bounds);

  graphics_context_set_text_color(ctx, GColorLightGray);
  graphics_draw_text(ctx, pbl_i18n_get("Recording", data),
                     fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
                     GRect(margin, middle - 54, width, 30), GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, nullptr);

  graphics_context_set_text_color(ctx, GColorWhite);
  graphics_draw_text(ctx, data->elapsed_text,
                     fonts_get_system_font(FONT_KEY_LECO_32_BOLD_NUMBERS),
                     GRect(margin, middle - 18, width, 40), GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, nullptr);

  graphics_context_set_text_color(ctx, GColorLightGray);
  graphics_draw_text(ctx, pbl_i18n_get("Press to stop", data),
                     fonts_get_system_font(FONT_KEY_GOTHIC_18),
                     GRect(margin, middle + 30, width, 26), GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, nullptr);
}

static void prv_record_stop_click(ClickRecognizerRef recognizer, void *context) {
  AloRecordAppData *data = app_state_get_user_data();

  if (data->stopped_by_user) {
    return;
  }
  data->stopped_by_user = true;
  if (alo_is_recording()) {
    alo_record_stop(ALO_RECORD_REASON_USER);
    (void)alo_feel(ALO_FEEL_PAUSED);
  }
  app_window_stack_pop_all(false /* animated */);
}

static void prv_record_click_config(void *context) {
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_record_stop_click);
  window_single_click_subscribe(BUTTON_ID_BACK, prv_record_stop_click);
  window_single_click_subscribe(BUTTON_ID_UP, prv_record_stop_click);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_record_stop_click);
}

static void prv_record_tick(struct pbl_tm *tick_time, TimeUnits units_changed) {
  AloRecordAppData *data = app_state_get_user_data();

  if (!alo_is_recording()) {
    app_window_stack_pop_all(false /* animated */);
    return;
  }
  prv_format_elapsed(data);
  layer_mark_dirty(window_get_root_layer(&data->window));
}

static void prv_record_alo_changed(void *unused, void *context) {
  if (!alo_is_recording()) {
    app_window_stack_pop_all(false /* animated */);
  }
}

static void prv_record_main(void) {
  if (alo_is_recording()) {
    alo_record_stop(ALO_RECORD_REASON_USER);
    (void)alo_feel(ALO_FEEL_PAUSED);
    prv_finish(ALO_OK, pbl_i18n_noop("Stopped"));
    return;
  }

  const enum alo_error error = alo_record_start(ALO_SOURCE_BUTTON);
  if (error != ALO_OK) {
    prv_finish(error, pbl_i18n_noop("Recording"));
    return;
  }

  AloRecordAppData *data = app_malloc_check(sizeof(*data));
  *data = (AloRecordAppData){
    .alo_subscriber = {.chan = &alo_chan, .fn = prv_record_alo_changed, .context = data},
    .started_ms = pbl_uptime_ms(),
  };
  prv_format_elapsed(data);
  app_state_set_user_data(data);

  window_init(&data->window, WINDOW_NAME("alo record"));
  window_set_background_color(&data->window, GColorBlack);
  window_set_overrides_back_button(&data->window, true);
  window_set_click_config_provider(&data->window, prv_record_click_config);
  layer_set_update_proc(window_get_root_layer(&data->window), prv_record_update_proc);
  app_exit_reason_set(APP_EXIT_ACTION_PERFORMED_SUCCESSFULLY);
  app_window_stack_push(&data->window, true /* animated */);

  tick_timer_service_subscribe(SECOND_UNIT, prv_record_tick);
  pbl_wire_subscribe(&data->alo_subscriber);

  app_event_loop();

  pbl_wire_unsubscribe(&data->alo_subscriber);
  tick_timer_service_unsubscribe();
  const bool stopped_by_user = data->stopped_by_user;
  if (alo_is_recording()) {
    alo_record_stop(ALO_RECORD_REASON_USER);
  }
  pbl_i18n_free_all(data);
  app_free(data);

  if (stopped_by_user) {
    SimpleDialog *simple_dialog = simple_dialog_create(WINDOW_NAME("alo stopped"));
    Dialog *dialog = simple_dialog_get_dialog(simple_dialog);
    dialog_set_text(dialog, pbl_i18n_get(pbl_i18n_noop("Stopped"), dialog));
    dialog_set_icon(dialog, RESOURCE_ID_GENERIC_CONFIRMATION_LARGE);
    dialog_set_timeout(dialog, 900);
    pbl_i18n_free_all(dialog);
    app_simple_dialog_push(simple_dialog);
    app_event_loop();
  }
}

static void prv_mark_main(void) {
  const enum alo_error error = alo_mark(ALO_SOURCE_BUTTON);

  if (error == ALO_OK) {
    (void)alo_feel(ALO_FEEL_MARKED);
  }
  prv_finish(error, pbl_i18n_noop("Marked"));
}

static void prv_lock_main(void) {
  const enum alo_error error = alo_lock();

  if (error == ALO_OK) {
    (void)alo_feel(ALO_FEEL_PAUSED);
  }
  prv_finish(error, pbl_i18n_noop("Locked"));
}

const PebbleProcessMd *alo_record_get_app_info(void) {
  static const PebbleProcessMdSystem s_app_info = {
    .common =
        {
          .main_func = prv_record_main,
          .uuid =
              {0xA1, 0x00, 0x00, 0x01, 0x41, 0x4C, 0x4F, 0x4F, 0x53, 0x42, 0x4C, 0x45, 0x00, 0x00,
               0x00, 0xF1},
          .visibility = ProcessVisibilityQuickLaunch,
        },
    .name = pbl_i18n_noop("alo Record"),
    .icon_resource_id = RESOURCE_ID_AUDIO_CASSETTE_TINY,
  };
  return &s_app_info.common;
}

const PebbleProcessMd *alo_mark_get_app_info(void) {
  static const PebbleProcessMdSystem s_app_info = {
    .common =
        {
          .main_func = prv_mark_main,
          .uuid =
              {0xA1, 0x00, 0x00, 0x01, 0x41, 0x4C, 0x4F, 0x4F, 0x53, 0x42, 0x4C, 0x45, 0x00, 0x00,
               0x00, 0xF2},
          .visibility = ProcessVisibilityQuickLaunch,
        },
    .name = pbl_i18n_noop("alo Mark"),
    .icon_resource_id = RESOURCE_ID_GENERIC_PIN_TINY,
  };
  return &s_app_info.common;
}

const PebbleProcessMd *alo_lock_get_app_info(void) {
  static const PebbleProcessMdSystem s_app_info = {
    .common =
        {
          .main_func = prv_lock_main,
          .uuid =
              {0xA1, 0x00, 0x00, 0x01, 0x41, 0x4C, 0x4F, 0x4F, 0x53, 0x42, 0x4C, 0x45, 0x00, 0x00,
               0x00, 0xF3},
          .visibility = ProcessVisibilityQuickLaunch,
        },
    .name = pbl_i18n_noop("alo Privacy Lock"),
  };
  return &s_app_info.common;
}

#endif // CONFIG_SERVICE_ALO
