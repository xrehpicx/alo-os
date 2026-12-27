/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! The screens of the alo service: the pairing prompt, the first boot prompt, the notes, the calm
//! pages, and the recording bar with its little brother, the listening dot.

#ifdef CONFIG_SERVICE_ALO

#include <stdio.h>
#include <string.h>

#include <pbl/i18n/i18n.h>
#include <pbl/kernel/malloc.h>
#include <pbl/util/trig.h>

#include <pebble/applib/graphics/fonts.h>
#include <pebble/applib/ui/vibes.h>
#include <pebble/graphics/draw/circle.h>
#include <pebble/graphics/draw/graphics.h>
#include <pebble/graphics/fonts/fonts.h>
#include <pebble/graphics/text/text.h>
#include <pebble/graphics/ui/window_private.h>
#include <pebble/graphics/ui/window_stack.h>
#include <pebble/popups/alo_ring.h>
#include <pebble/popups/alo_ui.h>
#include <pebble/services/alo/alo.h>
#include <pebble/services/alo/alo_indicator.h>
#include <pebble/services/clock.h>
#include <pebble/services/compositor/compositor.h>
#include <pebble/services/evented_timer.h>
#include <pebble/services/light.h>
#include <pebble/services/tick_timer.h>
#include <pebble/services/time.h>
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

static Dialog *prv_show_dialog(const char *text, uint32_t icon, uint32_t timeout_ms) {
  SimpleDialog *simple_dialog = simple_dialog_create(WINDOW_NAME("alo"));

  if (simple_dialog == nullptr) {
    return nullptr;
  }
  Dialog *dialog = simple_dialog_get_dialog(simple_dialog);
  dialog_set_text(dialog, pbl_i18n_get(text, dialog));
  dialog_set_icon(dialog, icon);
  dialog_set_background_color(dialog, GColorWhite);
  dialog_set_timeout(dialog, timeout_ms);
  simple_dialog_push(simple_dialog, modal_manager_get_window_stack(ModalPriorityGeneric));
  pbl_i18n_free_all(dialog);
  return dialog;
}

void alo_ui_pairing_ended(void *success) {
  if (s_prompt != nullptr) {
    s_prompt->answered = true;
    window_stack_remove(&s_prompt->window, true /* animated */);
  }
  if (success != nullptr) {
    vibes_short_pulse();
    (void)prv_show_dialog(pbl_i18n_noop("Connected to alo"), RESOURCE_ID_GENERIC_CONFIRMATION_LARGE,
                          1500);
  }
}

// First boot
////////////////////////////////////////////////////////////////////////////////////////////////////

void alo_ui_show_welcome(void *unused) {
  (void)prv_show_dialog(pbl_i18n_noop("Open alo on iPhone to connect"),
                        RESOURCE_ID_GENERIC_CONFIRMATION_LARGE, 8000);
}

// Notes
////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef CONFIG_SERVICE_ALO_TEST_RESET
static uint32_t s_notes_shown;

uint32_t alo_ui_notes_shown(void) {
  return s_notes_shown;
}
#endif

void alo_ui_show_note(void *data) {
  static const struct {
    const char *text;
    uint32_t icon;
  } s_notes[] = {
    [ALO_NOTE_MARKED] = {pbl_i18n_noop("Marked"), RESOURCE_ID_GENERIC_CONFIRMATION_LARGE},
    [ALO_NOTE_STRUCK] = {pbl_i18n_noop("Struck"), RESOURCE_ID_GENERIC_CONFIRMATION_LARGE},
    [ALO_NOTE_PAUSING] = {pbl_i18n_noop("Asking alo..."), RESOURCE_ID_GENERIC_QUESTION_LARGE},
    [ALO_NOTE_PAUSED] = {pbl_i18n_noop("Paused"), RESOURCE_ID_GENERIC_CONFIRMATION_LARGE},
    [ALO_NOTE_NOT_PAUSED] = {pbl_i18n_noop("Not paused"), RESOURCE_ID_GENERIC_WARNING_LARGE},
    [ALO_NOTE_OPEN_ALO] = {pbl_i18n_noop("iPhone not paused"), RESOURCE_ID_GENERIC_WARNING_LARGE},
    [ALO_NOTE_UPDATE_ALO] =
        {pbl_i18n_noop("Update alo on iPhone"), RESOURCE_ID_GENERIC_WARNING_LARGE},
    [ALO_NOTE_LEFT_PHONE] = {pbl_i18n_noop("Left your phone?"), RESOURCE_ID_GENERIC_WARNING_LARGE},
    [ALO_NOTE_STOPPED] = {pbl_i18n_noop("Stopped"), RESOURCE_ID_GENERIC_CONFIRMATION_LARGE},
  };
  static Dialog *s_dialog;
  const enum alo_note note = (enum alo_note)(uintptr_t)data;

#ifdef CONFIG_SERVICE_ALO_TEST_RESET
  s_notes_shown = ((s_notes_shown & ~15U) + 16U) | (uint32_t)note;
#endif
  // The last word replaces the one before: "Asking" must not outlive its answer.
  if (s_dialog != nullptr &&
      window_stack_contains_window(modal_manager_get_window_stack(ModalPriorityGeneric),
                                   &s_dialog->window)) {
    window_stack_remove(&s_dialog->window, false /* animated */);
  }
  s_dialog = prv_show_dialog(s_notes[note].text, s_notes[note].icon,
                             note == ALO_NOTE_PAUSING ? 9000 : 1500);
}

// Nightstand and first light
////////////////////////////////////////////////////////////////////////////////////////////////////

#define FIRST_LIGHT_MS 12000

typedef struct CalmPage {
  Window window;
  struct pbl_wire_subscriber alo_subscriber;
  struct pbl_wire_subscriber tick_subscriber;
  EventedTimerID timer;
  enum alo_line_page page;
} CalmPage;

static CalmPage *s_pages[ALO_NUM_LINES];

static void prv_page_update(Layer *layer, GContext *ctx) {
  CalmPage *page = window_get_user_data(layer_get_window(layer));
  const GRect bounds = DISPLAY_RECT;
  const int16_t middle = PBL_DISPLAY_HEIGHT / 2;
  char line[ALO_LINE_MAX_LEN + 1];
  char time_text[8];
  struct pbl_tm now;

  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, &bounds);
  if (page->page == ALO_LINE_NIGHTSTAND) {
    alo_ring_draw_closed(ctx, &bounds);
  }
  // Asked for with each frame: locked, or unknown whether it is, there is no line.
  const bool has_line = alo_get_line(page->page, line);

  clock_get_time_tm(&now);
  pbl_strftime_r(time_text, sizeof(time_text), clock_is_24h_style() ? "%H:%M" : "%l:%M", &now);
  graphics_context_set_text_color(ctx, GColorLightGray);
  graphics_draw_text(ctx, (time_text[0] == ' ') ? &time_text[1] : time_text,
                     fonts_get_system_font(FONT_KEY_LECO_32_BOLD_NUMBERS),
                     GRect(0, has_line ? middle - 56 : middle - 20, bounds.size.w, 40),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, nullptr);
  if (has_line) {
    const int16_t margin = PBL_IF_ROUND_ELSE(38, 30);
    graphics_context_set_text_color(ctx, GColorWhite);
    graphics_draw_text(ctx, line, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
                       GRect(margin, middle - 14, bounds.size.w - (2 * margin), 84),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, nullptr);
  }
  memset(line, 0, sizeof(line));
}

static void prv_page_changed(void *data, void *context) {
  CalmPage *page = context;
  char line[ALO_LINE_MAX_LEN + 1];

  // The first light is nothing but its line.
  if (page->page == ALO_LINE_FIRST_LIGHT && !alo_get_line(page->page, line)) {
    window_stack_remove(&page->window, true /* animated */);
    return;
  }
  memset(line, 0, sizeof(line));
  layer_mark_dirty(&page->window.layer);
}

static void prv_page_timeout(void *context) {
  CalmPage *page = context;

  page->timer = EVENTED_TIMER_INVALID_ID;
  window_stack_remove(&page->window, true /* animated */);
}

static void prv_page_unload(Window *window) {
  CalmPage *page = window_get_user_data(window);

  pbl_wire_unsubscribe(&page->alo_subscriber);
  pbl_wire_unsubscribe(&page->tick_subscriber);
  if (page->timer != EVENTED_TIMER_INVALID_ID) {
    evented_timer_cancel(page->timer);
  }
  s_pages[page->page] = nullptr;
  pbl_free(page);
}

static void prv_show_page(enum alo_line_page which, uint32_t timeout_ms) {
  if (s_pages[which] != nullptr) {
    return;
  }
  CalmPage *page = pbl_zalloc(sizeof(*page));
  if (page == nullptr) {
    return;
  }
  s_pages[which] = page;
  page->page = which;
  page->timer = EVENTED_TIMER_INVALID_ID;
  window_init(&page->window, WINDOW_NAME("alo page"));
  window_set_user_data(&page->window, page);
  window_set_background_color(&page->window, GColorBlack);
  layer_set_update_proc(&page->window.layer, prv_page_update);
  window_set_window_handlers(&page->window, &(WindowHandlers){.unload = prv_page_unload});
  page->alo_subscriber =
      (struct pbl_wire_subscriber){.chan = &alo_chan, .fn = prv_page_changed, .context = page};
  page->tick_subscriber = (struct pbl_wire_subscriber){
    .chan = &tick_timer_chan,
    .fn = prv_page_changed,
    .context = page
  };
  pbl_wire_subscribe(&page->alo_subscriber);
  pbl_wire_subscribe(&page->tick_subscriber);
  if (timeout_ms > 0) {
    page->timer = evented_timer_register(timeout_ms, false /* repeating */, prv_page_timeout, page);
  }
  // Below notifications and alarms. Any button takes it away.
  modal_window_push(&page->window, ModalPriorityGeneric, true /* animated */);
}

void alo_ui_nightstand(void *on) {
  if (on != nullptr) {
    prv_show_page(ALO_LINE_NIGHTSTAND, 0);
  } else if (s_pages[ALO_LINE_NIGHTSTAND] != nullptr) {
    window_stack_remove(&s_pages[ALO_LINE_NIGHTSTAND]->window, true /* animated */);
  }
}

bool alo_ui_nightstand_is_on(void) {
  return s_pages[ALO_LINE_NIGHTSTAND] != nullptr;
}

void alo_ui_first_light(void *unused) {
  char line[ALO_LINE_MAX_LEN + 1];

  if (alo_get_line(ALO_LINE_FIRST_LIGHT, line)) {
    prv_show_page(ALO_LINE_FIRST_LIGHT, FIRST_LIGHT_MS);
  }
  memset(line, 0, sizeof(line));
}

// Recording border and listening dot
////////////////////////////////////////////////////////////////////////////////////////////////////

#define BORDER_WIDTH 5
#define DOT_RADIUS   4

void alo_ui_recording_changed(void *unused) {
  // Whatever is on the screen: the recording border comes or goes with the next frame.
  if (alo_is_recording()) {
    light_enable_interaction();
  }
  compositor_redraw();
}

enum alo_indicator alo_indicator_due(void) {
  return alo_is_recording()   ? ALO_INDICATOR_BAR
         : alo_is_listening() ? ALO_INDICATOR_DOT
                              : ALO_INDICATOR_NONE;
}

//! At the top, in the middle on the round watch. A black ring keeps it visible on any color.
static void prv_draw_dot(GContext *ctx) {
  const GPoint center =
      PBL_IF_ROUND_ELSE(GPoint(PBL_DISPLAY_WIDTH / 2, 30), GPoint(PBL_DISPLAY_WIDTH - 12, 12));

  graphics_context_set_antialiased(ctx, true);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_circle(ctx, center, DOT_RADIUS + 3);
  graphics_context_set_fill_color(ctx, GColorRed);
  graphics_fill_circle(ctx, center, DOT_RADIUS);
}

//! Tasteful red perimeter border around the display with a soft white dot nestled into the right
//! edge so recording stays unmistakable without obscuring the watchface.
static void prv_draw_bar(GContext *ctx) {
  const int16_t w = PBL_DISPLAY_WIDTH;
  const int16_t h = PBL_DISPLAY_HEIGHT;

  graphics_context_set_antialiased(ctx, true);
  graphics_context_set_fill_color(ctx, GColorRed);

#if PBL_ROUND
  graphics_fill_radial(ctx, DISPLAY_RECT, GOvalScaleModeFitCircle, BORDER_WIDTH, 0,
                       TRIG_MAX_ANGLE);
  // Subtle red swell along the right rim (3 o'clock) cradling a crisp white recording dot.
  graphics_fill_circle(ctx, GPoint(w - 8, h / 2), 7);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_circle(ctx, GPoint(w - 7, h / 2), 3);
#else
  graphics_fill_rect(ctx, &GRect(0, 0, w, BORDER_WIDTH));
  graphics_fill_rect(ctx, &GRect(0, h - BORDER_WIDTH, w, BORDER_WIDTH));
  graphics_fill_rect(ctx, &GRect(0, 0, BORDER_WIDTH, h));
  graphics_fill_rect(ctx, &GRect(w - BORDER_WIDTH, 0, BORDER_WIDTH, h));
  // Soften the four inner corners so the border wraps organically around the bezel.
  graphics_fill_circle(ctx, GPoint(BORDER_WIDTH, BORDER_WIDTH), 2);
  graphics_fill_circle(ctx, GPoint(w - BORDER_WIDTH - 1, BORDER_WIDTH), 2);
  graphics_fill_circle(ctx, GPoint(BORDER_WIDTH, h - BORDER_WIDTH - 1), 2);
  graphics_fill_circle(ctx, GPoint(w - BORDER_WIDTH - 1, h - BORDER_WIDTH - 1), 2);
  // Subtle red swell blending into the right border cradling a crisp white dot.
  graphics_fill_circle(ctx, GPoint(w - 6, h / 2), 6);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_circle(ctx, GPoint(w - 5, h / 2), 3);
#endif
}

void alo_indicator_draw(GContext *ctx, enum alo_indicator which) {
  if (which == ALO_INDICATOR_BAR) {
    prv_draw_bar(ctx);
  } else if (which == ALO_INDICATOR_DOT) {
    prv_draw_dot(ctx);
  }
}

#endif // CONFIG_SERVICE_ALO
