/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! What alo does from any watchface, for Quick Launch: hold a button, and it is done.

#ifdef CONFIG_SERVICE_ALO

#include <pbl/i18n/i18n.h>

#include <pebble/applib/app.h>
#include <pebble/applib/app_exit_reason.h>
#include <pebble/process_management/pebble_process_md.h>
#include <pebble/services/alo/alo.h>
#include <pebble/services/vibe_pattern.h>
#include <pebble/ui/dialogs/simple_dialog.h>
#include <resource/resource_ids.auto.h>

#define DIALOG_MS 1200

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
    default:
      return pbl_i18n_noop("Try again");
  }
}

static void prv_finish(enum alo_error error, const char *done) {
  SimpleDialog *simple_dialog = simple_dialog_create(WINDOW_NAME("alo action"));
  Dialog *dialog = simple_dialog_get_dialog(simple_dialog);

  (void)vibe_pattern_enqueue_effect(error == ALO_OK ? VibeEffect_Click : VibeEffect_Tick, 100);
  vibe_pattern_trigger_start();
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

static void prv_record_main(void) {
  if (alo_is_recording()) {
    alo_record_stop(ALO_RECORD_REASON_USER);
    prv_finish(ALO_OK, pbl_i18n_noop("Stopped"));
  } else {
    prv_finish(alo_record_start(), pbl_i18n_noop("Recording"));
  }
}

static void prv_mark_main(void) {
  prv_finish(alo_mark(ALO_SOURCE_BUTTON), pbl_i18n_noop("Marked"));
}

static void prv_lock_main(void) {
  prv_finish(alo_lock(), pbl_i18n_noop("Locked"));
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
