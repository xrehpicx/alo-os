/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! The built-in alo system app: one native PebbleOS home for recording, marking, pausing,
//! Ghost Mode, Privacy Lock, watchface mic, pairing, and forgetting — with PebbleOS's native
//! MenuLayer spring animations, orange highlight chrome, animated dialogs, and a live breathing
//! recording screen.

#ifdef CONFIG_SERVICE_ALO

#include <stdio.h>

#include <pbl/i18n/i18n.h>
#include <pbl/kernel/time.h>

#include <pebble/applib/app.h>
#include <pebble/applib/app_malloc.h>
#include <pebble/applib/graphics/fonts.h>
#include <pebble/applib/tick_timer_service.h>
#include <pebble/applib/ui/status_bar_layer.h>
#include <pebble/graphics/animation/animation.h>
#include <pebble/graphics/draw/circle.h>
#include <pebble/graphics/draw/graphics.h>
#include <pebble/graphics/fonts/fonts.h>
#include <pebble/graphics/text/text.h>
#include <pebble/graphics/ui/menu_cell_layer.h>
#include <pebble/graphics/ui/menu_layer.h>
#include <pebble/graphics/ui/window_private.h>
#include <pebble/process_management/pebble_process_md.h>
#include <pebble/process_state/app_state/app_state.h>
#include <pebble/services/alo/alo.h>
#include <pebble/services/bluetooth/pairability.h>
#include <pebble/shell/normal/app_idle_timeout.h>
#include <pebble/shell/prefs.h>
#include <pebble/shell/system_theme.h>
#include <pebble/ui/app_window_stack.h>
#include <pebble/ui/dialogs/confirmation_dialog.h>
#include <pebble/ui/dialogs/simple_dialog.h>
#include <pebble/ui/preferred_durations.h>
#include <pebble/ui/ui.h>
#include <resource/resource_ids.auto.h>

#define ALO_ACCENT_COLOR PBL_IF_COLOR_ELSE(GColorOrange, GColorBlack)

typedef enum {
  AloAppRowRecord = 0,
  AloAppRowMark,
  AloAppRowPause,
  AloAppRowGhost,
  AloAppRowLock,
  AloAppRowFaceMic,
  AloAppRowStatus,
  AloAppRowForget,
  AloAppRow_Count,
} AloAppRow;

typedef struct AloAppData {
  Window window;
  StatusBarLayer status_layer;
  MenuLayer menu_layer;
  struct pbl_wire_subscriber alo_subscriber;
  struct pbl_wire_subscriber pref_subscriber;
  bool pairable;
} AloAppData;

typedef struct AloLiveRecWindow {
  Window window;
  struct pbl_wire_subscriber alo_subscriber;
  Animation *pulse_anim;
  uint64_t started_ms;
  uint32_t pulse_progress; //!< 0..ANIMATION_NORMALIZED_MAX
  char elapsed_text[16];
  bool stopped_by_user;
} AloLiveRecWindow;

static AloLiveRecWindow *s_live_rec;

// Helpers
////////////////////////////////////////////////////////////////////////////////////////////////////

static void prv_show_dialog(const char *text, uint32_t icon, GColor bg) {
  SimpleDialog *simple_dialog = simple_dialog_create(WINDOW_NAME("alo"));
  Dialog *dialog = simple_dialog_get_dialog(simple_dialog);

  dialog_set_text(dialog, pbl_i18n_get(text, dialog));
  dialog_set_icon(dialog, icon);
  dialog_set_background_color(dialog, bg);
  dialog_set_timeout(dialog, preferred_result_display_duration());
  app_simple_dialog_push(simple_dialog);
  pbl_i18n_free_all(dialog);
}

static const char *prv_describe_error(enum alo_error error) {
  switch (error) {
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
    case ALO_ERR_NOTHING:
      return pbl_i18n_noop("Ambient is off");
    default:
      return pbl_i18n_noop("Try again");
  }
}

// Animated Live Recording Window
////////////////////////////////////////////////////////////////////////////////////////////////////

static void prv_rec_format_elapsed(AloLiveRecWindow *rec) {
  const uint64_t now_ms = pbl_uptime_ms();
  const uint32_t seconds =
      (now_ms >= rec->started_ms) ? (uint32_t)((now_ms - rec->started_ms) / 1000U) : 0U;
  snprintf(rec->elapsed_text, sizeof(rec->elapsed_text), "%u:%02u",
           (unsigned int)(seconds / 60U), (unsigned int)(seconds % 60U));
}

static void prv_rec_pulse_update(Animation *animation, const AnimationProgress progress) {
  AloLiveRecWindow *rec = animation_get_context(animation);
  if (rec == nullptr) {
    return;
  }
  rec->pulse_progress = (uint32_t)progress;
  layer_mark_dirty(window_get_root_layer(&rec->window));
}

static const AnimationImplementation s_rec_pulse_impl = {
  .update = prv_rec_pulse_update,
};

static void prv_rec_update_proc(Layer *layer, GContext *ctx) {
  AloLiveRecWindow *rec = window_get_user_data(layer_get_window(layer));
  if (rec == nullptr) {
    return;
  }
  const GRect bounds = layer->bounds;
  const int16_t cx = bounds.size.w / 2;
  const int16_t cy = bounds.size.h / 2;
  const int16_t margin = PBL_IF_ROUND_ELSE(28, 16);
  const int16_t width = bounds.size.w - (2 * margin);

  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, &bounds);
  graphics_context_set_antialiased(ctx, true);

  // Smooth breathing halo expanding softly from behind the timer (0 -> 1 -> 0 triangle wave).
  const uint32_t half = ANIMATION_NORMALIZED_MAX / 2U;
  const uint32_t wave = (rec->pulse_progress <= half)
                            ? (rec->pulse_progress * 2U)
                            : ((ANIMATION_NORMALIZED_MAX - rec->pulse_progress) * 2U);
  const int16_t min_r = PBL_IF_ROUND_ELSE(58, 44);
  const int16_t max_r = PBL_IF_ROUND_ELSE(78, 60);
  const int16_t radius = min_r + (int16_t)(((int64_t)(max_r - min_r) * wave) /
                                           ANIMATION_NORMALIZED_MAX);

  graphics_context_set_stroke_width(ctx, 2);
  graphics_context_set_stroke_color(ctx, PBL_IF_COLOR_ELSE(GColorDarkCandyAppleRed, GColorDarkGray));
  graphics_draw_circle(ctx, GPoint(cx, cy - 4), (uint16_t)radius);

  graphics_context_set_text_color(ctx, PBL_IF_COLOR_ELSE(GColorSunsetOrange, GColorLightGray));
  graphics_draw_text(ctx, pbl_i18n_get("Recording", rec),
                     fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
                     GRect(margin, cy - 48, width, 24), GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, nullptr);

  graphics_context_set_text_color(ctx, GColorWhite);
  graphics_draw_text(ctx, rec->elapsed_text,
                     fonts_get_system_font(FONT_KEY_LECO_32_BOLD_NUMBERS),
                     GRect(margin, cy - 22, width, 40), GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, nullptr);

  graphics_context_set_text_color(ctx, GColorLightGray);
  graphics_draw_text(ctx, pbl_i18n_get("Press or cover to stop", rec),
                     fonts_get_system_font(FONT_KEY_GOTHIC_14),
                     GRect(margin, cy + 28, width, 22), GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, nullptr);
}

static void prv_rec_stop_click(ClickRecognizerRef recognizer, void *context) {
  AloLiveRecWindow *rec = s_live_rec;
  if (rec == nullptr || rec->stopped_by_user) {
    return;
  }
  rec->stopped_by_user = true;
  if (alo_is_recording()) {
    alo_record_stop(ALO_RECORD_REASON_USER);
    (void)alo_feel(ALO_FEEL_PAUSED);
  }
  app_window_stack_remove(&rec->window, true /* animated */);
  prv_show_dialog(pbl_i18n_noop("Stopped"), RESOURCE_ID_GENERIC_CONFIRMATION_LARGE,
                  ALO_ACCENT_COLOR);
}

static void prv_rec_click_config(void *context) {
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_rec_stop_click);
  window_single_click_subscribe(BUTTON_ID_BACK, prv_rec_stop_click);
  window_single_click_subscribe(BUTTON_ID_UP, prv_rec_stop_click);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_rec_stop_click);
}

static void prv_rec_tick(struct pbl_tm *tick_time, TimeUnits units_changed) {
  if (s_live_rec == nullptr) {
    return;
  }
  if (!alo_is_recording()) {
    app_window_stack_remove(&s_live_rec->window, true /* animated */);
    return;
  }
  prv_rec_format_elapsed(s_live_rec);
  layer_mark_dirty(window_get_root_layer(&s_live_rec->window));
}

static void prv_rec_alo_changed(void *unused, void *context) {
  AloLiveRecWindow *rec = context;
  if (rec != nullptr && !alo_is_recording()) {
    app_window_stack_remove(&rec->window, true /* animated */);
  }
}

static void prv_rec_window_unload(Window *window) {
  AloLiveRecWindow *rec = window_get_user_data(window);
  if (rec == nullptr) {
    return;
  }
  if (rec->pulse_anim != nullptr) {
    animation_unschedule(rec->pulse_anim);
    animation_destroy(rec->pulse_anim);
    rec->pulse_anim = nullptr;
  }
  pbl_wire_unsubscribe(&rec->alo_subscriber);
  tick_timer_service_unsubscribe();
  if (s_live_rec == rec) {
    s_live_rec = nullptr;
  }
  pbl_i18n_free_all(rec);
  app_free(rec);
}

static void prv_push_live_recording(void) {
  if (s_live_rec != nullptr) {
    return;
  }
  AloLiveRecWindow *rec = app_zalloc_check(sizeof(*rec));
  s_live_rec = rec;
  rec->started_ms = pbl_uptime_ms();
  rec->alo_subscriber = (struct pbl_wire_subscriber){
    .chan = &alo_chan,
    .fn = prv_rec_alo_changed,
    .context = rec,
  };
  prv_rec_format_elapsed(rec);

  window_init(&rec->window, WINDOW_NAME("alo record"));
  window_set_user_data(&rec->window, rec);
  window_set_background_color(&rec->window, GColorBlack);
  window_set_overrides_back_button(&rec->window, true);
  window_set_click_config_provider(&rec->window, prv_rec_click_config);
  window_set_window_handlers(&rec->window, &(WindowHandlers){
                                               .unload = prv_rec_window_unload,
                                           });
  layer_set_update_proc(window_get_root_layer(&rec->window), prv_rec_update_proc);

  tick_timer_service_subscribe(SECOND_UNIT, prv_rec_tick);
  pbl_wire_subscribe(&rec->alo_subscriber);

  rec->pulse_anim = animation_create();
  if (rec->pulse_anim != nullptr) {
    animation_set_duration(rec->pulse_anim, 1800);
    animation_set_curve(rec->pulse_anim, AnimationCurveEaseInOut);
    animation_set_play_count(rec->pulse_anim, ANIMATION_PLAY_COUNT_INFINITE);
    animation_set_implementation(rec->pulse_anim, &s_rec_pulse_impl);
    animation_set_handlers(rec->pulse_anim, (AnimationHandlers){}, rec);
    animation_schedule(rec->pulse_anim);
  }

  app_window_stack_push(&rec->window, true /* animated */);
}

// Forget confirmation
////////////////////////////////////////////////////////////////////////////////////////////////////

static void prv_forget_confirmed(ClickRecognizerRef recognizer, void *context) {
  confirmation_dialog_pop((ConfirmationDialog *)context);
  if (alo_unpair() == ALO_OK) {
    prv_show_dialog(pbl_i18n_noop("Forgotten"), RESOURCE_ID_GENERIC_CONFIRMATION_LARGE,
                    ALO_ACCENT_COLOR);
  } else {
    prv_show_dialog(pbl_i18n_noop("Unlock in alo first"), RESOURCE_ID_GENERIC_WARNING_LARGE,
                    PBL_IF_COLOR_ELSE(GColorYellow, GColorWhite));
  }
}

static void prv_forget_declined(ClickRecognizerRef recognizer, void *context) {
  confirmation_dialog_pop((ConfirmationDialog *)context);
}

static void prv_forget_click_config(void *context) {
  window_single_click_subscribe(BUTTON_ID_UP, prv_forget_confirmed);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_forget_declined);
  window_single_click_subscribe(BUTTON_ID_BACK, prv_forget_declined);
}

static void prv_ask_to_forget(void) {
  ConfirmationDialog *confirmation = confirmation_dialog_create("Forget alo");
  Dialog *dialog = confirmation_dialog_get_dialog(confirmation);

  dialog_set_text(dialog, pbl_i18n_get("Forget alo?", dialog));
  dialog_set_icon(dialog, RESOURCE_ID_GENERIC_QUESTION_LARGE);
  dialog_set_background_color(dialog, PBL_IF_COLOR_ELSE(GColorYellow, GColorWhite));
  confirmation_dialog_set_click_config_provider(confirmation, prv_forget_click_config);
  app_confirmation_dialog_push(confirmation);
  pbl_i18n_free_all(dialog);
}

// Menu callbacks
////////////////////////////////////////////////////////////////////////////////////////////////////

static uint16_t prv_get_num_rows(MenuLayer *menu_layer, uint16_t section_index, void *context) {
  return alo_is_paired() ? AloAppRow_Count : 1;
}

static int16_t prv_get_cell_height(MenuLayer *menu_layer, MenuIndex *cell_index, void *context) {
#if PBL_ROUND
  return menu_layer_is_index_selected(menu_layer, cell_index)
             ? MENU_CELL_ROUND_FOCUSED_SHORT_CELL_HEIGHT
             : MENU_CELL_ROUND_UNFOCUSED_SHORT_CELL_HEIGHT;
#else
  return menu_cell_basic_cell_height();
#endif
}

static void prv_draw_row(GContext *ctx, const Layer *cell_layer, MenuIndex *cell_index,
                         void *context) {
  AloAppData *data = context;
  const char *title = nullptr;
  const char *subtitle = nullptr;

  if (!alo_is_paired()) {
    title = pbl_i18n_noop("Pair with alo");
    subtitle = alo_is_locked() ? pbl_i18n_noop("Locked") : pbl_i18n_noop("Open alo on iPhone");
  } else {
    switch ((AloAppRow)cell_index->row) {
      case AloAppRowRecord:
        title = alo_is_recording() ? pbl_i18n_noop("Stop Recording") : pbl_i18n_noop("Record");
        subtitle = alo_is_recording() ? pbl_i18n_noop("Live on watch") : pbl_i18n_noop("Voice note");
        break;
      case AloAppRowMark:
        title = pbl_i18n_noop("Mark Moment");
        subtitle = pbl_i18n_noop("Pin now in timeline");
        break;
      case AloAppRowPause:
        title = pbl_i18n_noop("Off the Record");
        subtitle = ((alo_get_phone_state() & ALO_PHONE_PAUSED) != 0)
                       ? pbl_i18n_noop("Paused")
                       : pbl_i18n_noop("Pause Ambient 15m");
        break;
      case AloAppRowGhost:
        title = pbl_i18n_noop("Ghost Mode");
        subtitle = alo_is_ghost() ? pbl_i18n_noop("On") : pbl_i18n_noop("Off");
        break;
      case AloAppRowLock:
        title = pbl_i18n_noop("Privacy Lock");
        subtitle = alo_is_locked() ? pbl_i18n_noop("On") : pbl_i18n_noop("Off");
        break;
      case AloAppRowFaceMic:
        title = pbl_i18n_noop("Watchface Mic");
        subtitle = alo_watchface_mic_is_enabled() ? pbl_i18n_noop("On") : pbl_i18n_noop("Off");
        break;
      case AloAppRowStatus:
        title = pbl_i18n_noop("iPhone Link");
        subtitle = alo_is_connected() ? pbl_i18n_noop("Connected") : pbl_i18n_noop("Waiting...");
        break;
      case AloAppRowForget:
        title = pbl_i18n_noop("Forget alo");
        subtitle = pbl_i18n_noop("Unpair watch");
        break;
      default:
        return;
    }
  }

  menu_cell_basic_draw(ctx, cell_layer, pbl_i18n_get(title, data),
                       subtitle ? pbl_i18n_get(subtitle, data) : nullptr, nullptr);
}

static void prv_select_click(MenuLayer *menu_layer, MenuIndex *cell_index, void *context) {
  AloAppData *data = context;

  if (!alo_is_paired()) {
    alo_invite_pairing();
    prv_show_dialog(pbl_i18n_noop("Open alo on iPhone to pair"),
                    RESOURCE_ID_GENERIC_CONFIRMATION_LARGE, ALO_ACCENT_COLOR);
    return;
  }

  switch ((AloAppRow)cell_index->row) {
    case AloAppRowRecord:
      if (alo_is_recording()) {
        alo_record_stop(ALO_RECORD_REASON_USER);
        (void)alo_feel(ALO_FEEL_PAUSED);
        prv_show_dialog(pbl_i18n_noop("Stopped"), RESOURCE_ID_GENERIC_CONFIRMATION_LARGE,
                        ALO_ACCENT_COLOR);
      } else {
        const enum alo_error error = alo_record_start(ALO_SOURCE_BUTTON);
        if (error == ALO_OK) {
          prv_push_live_recording();
        } else {
          (void)alo_feel(ALO_FEEL_UNDONE);
          prv_show_dialog(prv_describe_error(error), RESOURCE_ID_GENERIC_WARNING_LARGE,
                          PBL_IF_COLOR_ELSE(GColorYellow, GColorWhite));
        }
      }
      break;
    case AloAppRowMark: {
      const enum alo_error error = alo_mark(ALO_SOURCE_BUTTON);
      if (error == ALO_OK) {
        (void)alo_feel(ALO_FEEL_MARKED);
        prv_show_dialog(pbl_i18n_noop("Marked"), RESOURCE_ID_GENERIC_CONFIRMATION_LARGE,
                        ALO_ACCENT_COLOR);
      } else {
        (void)alo_feel(ALO_FEEL_UNDONE);
        prv_show_dialog(prv_describe_error(error), RESOURCE_ID_GENERIC_WARNING_LARGE,
                        PBL_IF_COLOR_ELSE(GColorYellow, GColorWhite));
      }
      break;
    }
    case AloAppRowPause: {
      const enum alo_error error = alo_off_the_record(ALO_SOURCE_BUTTON);
      if (error == ALO_OK) {
        prv_show_dialog(pbl_i18n_noop("Asking alo..."), RESOURCE_ID_GENERIC_QUESTION_LARGE,
                        ALO_ACCENT_COLOR);
      } else {
        (void)alo_feel(ALO_FEEL_UNDONE);
        prv_show_dialog(prv_describe_error(error), RESOURCE_ID_GENERIC_WARNING_LARGE,
                        PBL_IF_COLOR_ELSE(GColorYellow, GColorWhite));
      }
      break;
    }
    case AloAppRowGhost:
      if (alo_set_ghost(!alo_is_ghost()) == ALO_ERR_NOT_CONNECTED) {
        prv_show_dialog(pbl_i18n_noop("Open alo to turn it off"), RESOURCE_ID_GENERIC_WARNING_LARGE,
                        PBL_IF_COLOR_ELSE(GColorYellow, GColorWhite));
      }
      break;
    case AloAppRowLock:
      if (alo_is_locked()) {
        prv_show_dialog(pbl_i18n_noop("Unlock in alo"), RESOURCE_ID_GENERIC_WARNING_LARGE,
                        PBL_IF_COLOR_ELSE(GColorYellow, GColorWhite));
      } else {
        (void)alo_lock();
        (void)alo_feel(ALO_FEEL_PAUSED);
        prv_show_dialog(pbl_i18n_noop("Locked"), RESOURCE_ID_GENERIC_CONFIRMATION_LARGE,
                        ALO_ACCENT_COLOR);
      }
      break;
    case AloAppRowFaceMic:
      alo_watchface_mic_set_enabled(!alo_watchface_mic_is_enabled());
      break;
    case AloAppRowStatus:
      if (!alo_is_connected()) {
        alo_invite_pairing();
        prv_show_dialog(pbl_i18n_noop("Open alo on iPhone"), RESOURCE_ID_GENERIC_WARNING_LARGE,
                        PBL_IF_COLOR_ELSE(GColorYellow, GColorWhite));
      }
      break;
    case AloAppRowForget:
      prv_ask_to_forget();
      break;
    default:
      break;
  }
  menu_layer_reload_data(&data->menu_layer);
}

static void prv_reload(void *unused, void *context) {
  AloAppData *data = context;
  menu_layer_reload_data(&data->menu_layer);
  menu_layer_set_selected_index(&data->menu_layer, menu_layer_get_selected_index(&data->menu_layer),
                                MenuRowAlignCenter, true /* animated */);
}

// App lifecycle
////////////////////////////////////////////////////////////////////////////////////////////////////

static void prv_window_load(Window *window) {
  AloAppData *data = window_get_user_data(window);
  const GRect bounds = grect_inset(
      window->layer.bounds,
      GEdgeInsets(STATUS_BAR_LAYER_HEIGHT, 0, PBL_IF_ROUND_ELSE(STATUS_BAR_LAYER_HEIGHT, 0), 0));

  menu_layer_init(&data->menu_layer, &bounds);
  menu_layer_set_callbacks(&data->menu_layer, data,
                           &(MenuLayerCallbacks){
                             .get_num_rows = prv_get_num_rows,
                             .get_cell_height = prv_get_cell_height,
                             .draw_row = prv_draw_row,
                             .select_click = prv_select_click,
                           });
  menu_layer_set_highlight_colors(&data->menu_layer, ALO_ACCENT_COLOR,
                                  gcolor_legible_over(ALO_ACCENT_COLOR));
  menu_layer_set_click_config_onto_window(&data->menu_layer, window);
  menu_layer_set_scroll_wrap_around(&data->menu_layer,
                                    shell_prefs_get_menu_scroll_wrap_around_enable());
  menu_layer_set_scroll_vibe_on_wrap(
      &data->menu_layer, shell_prefs_get_menu_scroll_vibe_behavior() == MenuScrollVibeOnWrapAround);
  menu_layer_set_scroll_vibe_on_blocked(
      &data->menu_layer, shell_prefs_get_menu_scroll_vibe_behavior() == MenuScrollVibeOnLocked);
  layer_add_child(&window->layer, menu_layer_get_layer(&data->menu_layer));

  status_bar_layer_init(&data->status_layer);
  status_bar_layer_set_colors(&data->status_layer, ALO_ACCENT_COLOR,
                              gcolor_legible_over(ALO_ACCENT_COLOR));
  status_bar_layer_set_separator_mode(&data->status_layer, StatusBarLayerSeparatorModeNone);
  layer_add_child(&window->layer, status_bar_layer_get_layer(&data->status_layer));

  data->alo_subscriber = (struct pbl_wire_subscriber){
    .chan = &alo_chan,
    .fn = prv_reload,
    .context = data,
  };
  data->pref_subscriber = (struct pbl_wire_subscriber){
    .chan = &prefs_chan,
    .fn = prv_reload,
    .context = data,
  };
  pbl_wire_subscribe(&data->alo_subscriber);
  pbl_wire_subscribe(&data->pref_subscriber);

  if (!alo_is_paired()) {
    bt_pairability_use();
    data->pairable = true;
    alo_invite_pairing();
  }
}

static void prv_window_unload(Window *window) {
  AloAppData *data = window_get_user_data(window);

  pbl_wire_unsubscribe(&data->alo_subscriber);
  pbl_wire_unsubscribe(&data->pref_subscriber);
  if (data->pairable) {
    bt_pairability_release();
  }
  status_bar_layer_deinit(&data->status_layer);
  menu_layer_deinit(&data->menu_layer);
  pbl_i18n_free_all(data);
  app_free(data);
}

static void prv_alo_app_main(void) {
  AloAppData *data = app_zalloc_check(sizeof(*data));
  Window *window = &data->window;

  window_init(window, WINDOW_NAME("alo"));
  window_set_user_data(window, data);
  window_set_background_color(window, system_theme_get_bg_color());
  window_set_window_handlers(window, &(WindowHandlers){
                                         .load = prv_window_load,
                                         .unload = prv_window_unload,
                                     });
  app_window_stack_push(window, true /* animated */);
  app_idle_timeout_start(APP_IDLE_TIMEOUT_MENU_MS);
  app_event_loop();
}

const PebbleProcessMd *alo_app_get_info(void) {
  static const PebbleProcessMdSystem s_alo_app = {
    .common =
        {
          .main_func = prv_alo_app_main,
          // UUID: a1000001-414c-4f4f-5342-4c45000000f4
          .uuid =
              {0xA1, 0x00, 0x00, 0x01, 0x41, 0x4C, 0x4F, 0x4F, 0x53, 0x42, 0x4C, 0x45, 0x00, 0x00,
               0x00, 0xF4},
          .visibility = ProcessVisibilityShown,
        },
    .name = pbl_i18n_noop("alo"),
    .icon_resource_id = RESOURCE_ID_AUDIO_CASSETTE_TINY,
  };
  return &s_alo_app.common;
}

#endif // CONFIG_SERVICE_ALO
