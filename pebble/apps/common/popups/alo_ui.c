/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! The screens of the alo service: the pairing prompt, the first boot prompt and the recording bar.

#ifdef CONFIG_SERVICE_ALO

#include <stdio.h>

#include <pbl/i18n/i18n.h>
#include <pbl/kernel/malloc.h>

#include <pebble/applib/graphics/fonts.h>
#include <pebble/applib/ui/vibes.h>
#include <pebble/graphics/draw/circle.h>
#include <pebble/graphics/draw/graphics.h>
#include <pebble/graphics/fonts/fonts.h>
#include <pebble/graphics/text/text.h>
#include <pebble/graphics/ui/window_private.h>
#include <pebble/graphics/ui/window_stack.h>
#include <pebble/popups/alo_ui.h>
#include <pebble/services/alo/alo.h>
#include <pebble/services/alo/alo_indicator.h>
#include <pebble/services/compositor/compositor.h>
#include <pebble/services/light.h>
#include <pebble/ui/dialogs/simple_dialog.h>
#include <pebble/ui/modals/modal_manager.h>
#include <pebble/ui/ui.h>
#include <resource/resource_ids.auto.h>

#define DISPLAY_RECT GRect(0, 0, PBL_DISPLAY_WIDTH, PBL_DISPLAY_HEIGHT)

// Pairing prompt
////////////////////////////////////////////////////////////////////////////////////////////////////

typedef struct PairingPrompt {
  Window window;
  TextLayer title;
  TextLayer code;
  TextLayer hint;
  char code_text[8];
  bool answered;
} PairingPrompt;

static PairingPrompt *s_prompt;

static void prv_answer(bool accept) {
  if (s_prompt == nullptr || s_prompt->answered) {
    return;
  }
  s_prompt->answered = true;
  alo_answer_pairing(accept);
  if (accept) {
    text_layer_set_text(&s_prompt->hint, pbl_i18n_get("Finishing...", s_prompt));
  } else {
    window_stack_remove(&s_prompt->window, true /* animated */);
  }
}

static void prv_select_handler(ClickRecognizerRef recognizer, void *context) {
  prv_answer(true);
}

static void prv_back_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_prompt != nullptr && s_prompt->answered) {
    window_stack_remove(&s_prompt->window, true /* animated */);
    return;
  }
  prv_answer(false);
}

static void prv_click_config(void *context) {
  // A tap on the screen is a click of Select.
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_select_handler);
  window_single_click_subscribe(BUTTON_ID_BACK, prv_back_handler);
}

static void prv_add_text(Window *window, TextLayer *layer, GRect frame, const char *text,
                         const char *font_key) {
  text_layer_init_with_parameters(layer, &frame, text, fonts_get_system_font(font_key), GColorBlack,
                                  GColorClear, GTextAlignmentCenter,
                                  GTextOverflowModeTrailingEllipsis);
  layer_add_child(&window->layer, &layer->layer);
}

static void prv_prompt_load(Window *window) {
  const int16_t margin = PBL_IF_ROUND_ELSE(30, 8);
  const int16_t width = PBL_DISPLAY_WIDTH - (2 * margin);
  const int16_t middle = PBL_DISPLAY_HEIGHT / 2;

  prv_add_text(window, &s_prompt->title, GRect(margin, middle - 76, width, 34),
               pbl_i18n_get("Pair with alo?", s_prompt), FONT_KEY_GOTHIC_28_BOLD);
  prv_add_text(window, &s_prompt->code, GRect(0, middle - 34, PBL_DISPLAY_WIDTH, 50),
               s_prompt->code_text, FONT_KEY_LECO_42_NUMBERS);
  prv_add_text(window, &s_prompt->hint, GRect(margin, middle + 24, width, 56),
               pbl_i18n_get("Tap if alo shows the same code", s_prompt), FONT_KEY_GOTHIC_24_BOLD);
}

static void prv_prompt_unload(Window *window) {
  if (!s_prompt->answered) {
    alo_answer_pairing(false); // Something else took its place.
  }
  text_layer_deinit(&s_prompt->title);
  text_layer_deinit(&s_prompt->code);
  text_layer_deinit(&s_prompt->hint);
  pbl_i18n_free_all(s_prompt);
  pbl_free(s_prompt);
  s_prompt = nullptr;
}

void alo_ui_show_pairing(void *data) {
  const uint32_t code = (uint32_t)(uintptr_t)data;

  if (s_prompt != nullptr) {
    s_prompt->answered = true;
    window_stack_remove(&s_prompt->window, false /* animated */);
  }
  s_prompt = pbl_zalloc(sizeof(*s_prompt));
  if (s_prompt == nullptr) {
    alo_answer_pairing(false);
    return;
  }
  snprintf(s_prompt->code_text, sizeof(s_prompt->code_text), "%03u %03u",
           (unsigned int)((code / 1000U) % 1000U), (unsigned int)(code % 1000U));
  Window *window = &s_prompt->window;
  window_init(window, WINDOW_NAME("alo pairing"));
  window_set_background_color(window, GColorWhite);
  window_set_window_handlers(window, &(WindowHandlers){
                                       .load = prv_prompt_load,
                                       .unload = prv_prompt_unload,
                                     });
  window_set_overrides_back_button(window, true);
  window_set_click_config_provider(window, prv_click_config);
  modal_window_push(window, ModalPriorityCritical, true /* animated */);
  vibes_double_pulse();
  light_enable_interaction();
}

static void prv_show_dialog(const char *text, uint32_t icon, uint32_t timeout_ms) {
  SimpleDialog *simple_dialog = simple_dialog_create(WINDOW_NAME("alo"));

  if (simple_dialog == nullptr) {
    return;
  }
  Dialog *dialog = simple_dialog_get_dialog(simple_dialog);
  dialog_set_text(dialog, pbl_i18n_get(text, dialog));
  dialog_set_icon(dialog, icon);
  dialog_set_background_color(dialog, GColorWhite);
  dialog_set_timeout(dialog, timeout_ms);
  simple_dialog_push(simple_dialog, modal_manager_get_window_stack(ModalPriorityGeneric));
  pbl_i18n_free_all(dialog);
}

void alo_ui_pairing_ended(void *success) {
  if (s_prompt != nullptr) {
    s_prompt->answered = true;
    window_stack_remove(&s_prompt->window, true /* animated */);
  }
  if (success != nullptr) {
    vibes_short_pulse();
    prv_show_dialog(pbl_i18n_noop("Connected to alo"), RESOURCE_ID_GENERIC_CONFIRMATION_LARGE,
                    1500);
  }
}

// First boot
////////////////////////////////////////////////////////////////////////////////////////////////////

void alo_ui_show_welcome(void *unused) {
  prv_show_dialog(pbl_i18n_noop("Open alo on iPhone to connect"),
                  RESOURCE_ID_GENERIC_CONFIRMATION_LARGE, 8000);
}

// Recording bar
////////////////////////////////////////////////////////////////////////////////////////////////////

#define BAR_HEIGHT PBL_IF_ROUND_ELSE(44, 30)

void alo_ui_recording_changed(void *unused) {
  // Whatever is on the screen: the bar comes or goes with the next frame.
  if (alo_is_recording()) {
    light_enable_interaction();
  }
  compositor_redraw();
}

bool alo_indicator_is_visible(void) {
  return alo_is_recording();
}

void alo_indicator_draw(GContext *ctx) {
  static const char s_text[] = "REC";
  const GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  const int16_t text_width = 40;
  const int16_t dot_radius = 6;
  const int16_t content_width = (2 * dot_radius) + 6 + text_width;
  const int16_t left = (PBL_DISPLAY_WIDTH - content_width) / 2;
  const int16_t text_top = BAR_HEIGHT - 32;

  graphics_context_set_antialiased(ctx, true);
  graphics_context_set_fill_color(ctx, GColorRed);
  graphics_fill_rect(ctx, &GRect(0, 0, PBL_DISPLAY_WIDTH, BAR_HEIGHT));
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_circle(ctx, GPoint(left + dot_radius, text_top + 18), dot_radius);
  graphics_context_set_text_color(ctx, GColorWhite);
  graphics_draw_text(ctx, s_text, font,
                     GRect(left + (2 * dot_radius) + 6, text_top, text_width, 28),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, nullptr);
}

#endif // CONFIG_SERVICE_ALO
