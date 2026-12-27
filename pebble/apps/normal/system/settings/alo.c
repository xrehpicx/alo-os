/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_SERVICE_ALO

#include "alo.h"

#include "window.h"

#include <pbl/i18n/i18n.h>
#include <pbl/util/size.h>

#include <pebble/applib/app_malloc.h>
#include <pebble/apps/system/settings/menu.h>
#include <pebble/graphics/ui/menu_layer.h>
#include <pebble/services/alo/alo.h>
#include <pebble/services/bluetooth/pairability.h>
#include <pebble/ui/app_window_stack.h>
#include <pebble/ui/dialogs/confirmation_dialog.h>
#include <pebble/ui/dialogs/simple_dialog.h>
#include <resource/resource_ids.auto.h>

typedef enum {
  AloRowConnect, //!< Alone while there is no pairing.
  AloRowLock,
  AloRowGhost,
  AloRowRaise,
  AloRowFaceMic,
  AloRowForget,
  AloRow_Count,
} AloRow;

typedef struct SettingsAloData {
  SettingsCallbacks callbacks;
  struct pbl_wire_subscriber subscriber;
} SettingsAloData;

static void prv_show(const char *text, uint32_t icon) {
  SimpleDialog *simple_dialog = simple_dialog_create(WINDOW_NAME("alo"));
  Dialog *dialog = simple_dialog_get_dialog(simple_dialog);

  dialog_set_text(dialog, pbl_i18n_get(text, dialog));
  dialog_set_icon(dialog, icon);
  dialog_set_timeout(dialog, DIALOG_TIMEOUT_DEFAULT);
  app_simple_dialog_push(simple_dialog);
  pbl_i18n_free_all(dialog);
}

static void prv_forget_confirmed(ClickRecognizerRef recognizer, void *context) {
  confirmation_dialog_pop((ConfirmationDialog *)context);
  if (alo_unpair() == ALO_OK) {
    prv_show(pbl_i18n_noop("Forgotten"), RESOURCE_ID_GENERIC_CONFIRMATION_LARGE);
  } else {
    prv_show(pbl_i18n_noop("Unlock in alo first"), RESOURCE_ID_GENERIC_WARNING_LARGE);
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
  confirmation_dialog_set_click_config_provider(confirmation, prv_forget_click_config);
  app_confirmation_dialog_push(confirmation);
  pbl_i18n_free_all(dialog);
}

static void prv_select_click_cb(SettingsCallbacks *context, uint16_t row) {
  switch ((AloRow)row) {
    case AloRowConnect:
      if (!alo_is_paired()) {
        alo_invite_pairing();
        prv_show(pbl_i18n_noop("Open alo on iPhone to connect"),
                 RESOURCE_ID_GENERIC_CONFIRMATION_LARGE);
      }
      break;
    case AloRowLock:
      if (alo_is_locked()) {
        prv_show(pbl_i18n_noop("Unlock in alo"), RESOURCE_ID_GENERIC_WARNING_LARGE);
      } else {
        (void)alo_lock();
      }
      break;
    case AloRowGhost:
      if (alo_set_ghost(!alo_is_ghost()) == ALO_ERR_NOT_CONNECTED) {
        prv_show(pbl_i18n_noop("Open alo to turn it off"), RESOURCE_ID_GENERIC_WARNING_LARGE);
      }
      break;
    case AloRowRaise:
      alo_raise_set_enabled(!alo_raise_is_enabled());
      break;
    case AloRowFaceMic:
      alo_watchface_mic_set_enabled(!alo_watchface_mic_is_enabled());
      break;
    case AloRowForget:
      prv_ask_to_forget();
      break;
    default:
      break;
  }
  settings_menu_reload_data(SettingsMenuItemAlo);
}

static const char *prv_connect_subtitle(void) {
  if (!alo_is_paired()) {
    return alo_is_locked() ? pbl_i18n_noop("Locked") : pbl_i18n_noop("Not paired");
  }
  return alo_is_connected() ? pbl_i18n_noop("Connected") : pbl_i18n_noop("Paired");
}

static void prv_draw_row_cb(SettingsCallbacks *context, GContext *ctx, const Layer *cell_layer,
                            uint16_t row, bool selected) {
  const char *title = nullptr;
  const char *subtitle = nullptr;

  switch ((AloRow)row) {
    case AloRowConnect:
      title = pbl_i18n_noop("Pair with alo");
      subtitle = prv_connect_subtitle();
      break;
    case AloRowLock:
      title = pbl_i18n_noop("Privacy Lock");
      subtitle = alo_is_locked() ? pbl_i18n_noop("On") : pbl_i18n_noop("Off");
      break;
    case AloRowGhost:
      title = pbl_i18n_noop("Ghost Mode");
      subtitle = alo_is_ghost() ? pbl_i18n_noop("On") : pbl_i18n_noop("Off");
      break;
    case AloRowRaise:
      title = pbl_i18n_noop("Raise to Talk");
      subtitle = alo_raise_is_enabled() ? pbl_i18n_noop("On") : pbl_i18n_noop("Off");
      break;
    case AloRowFaceMic:
      title = pbl_i18n_noop("Watchface Mic");
      subtitle = alo_watchface_mic_is_enabled() ? pbl_i18n_noop("On") : pbl_i18n_noop("Off");
      break;
    case AloRowForget:
      title = pbl_i18n_noop("Forget alo");
      break;
    default:
      return;
  }
  menu_cell_basic_draw(ctx, cell_layer, pbl_i18n_get(title, context),
                       subtitle ? pbl_i18n_get(subtitle, context) : nullptr, nullptr);
}

static uint16_t prv_num_rows_cb(SettingsCallbacks *context) {
  return alo_is_paired() ? AloRow_Count : AloRowConnect + 1;
}

static void prv_changed(void *data, void *context) {
  settings_menu_reload_data(SettingsMenuItemAlo);
}

static void prv_deinit_cb(SettingsCallbacks *context) {
  SettingsAloData *data = (SettingsAloData *)context;

  pbl_wire_unsubscribe(&data->subscriber);
  bt_pairability_release();
  pbl_i18n_free_all(context);
  app_free(context);
}

static Window *prv_init(void) {
  SettingsAloData *data = app_malloc_check(sizeof(*data));

  *data = (SettingsAloData){
    .callbacks =
        {
          .deinit = prv_deinit_cb,
          .draw_row = prv_draw_row_cb,
          .select_click = prv_select_click_cb,
          .num_rows = prv_num_rows_cb,
        },
    .subscriber = {.chan = &alo_chan, .fn = prv_changed},
  };
  // As in the Bluetooth settings: a phone can find the watch while this is open.
  bt_pairability_use();
  alo_invite_pairing();
  pbl_wire_subscribe(&data->subscriber);
  return settings_window_create(SettingsMenuItemAlo, &data->callbacks);
}

const SettingsModuleMetadata *settings_alo_get_info(void) {
  static const SettingsModuleMetadata s_module_info = {
    .name = "alo",
    .init = prv_init,
  };

  return &s_module_info;
}

#endif // CONFIG_SERVICE_ALO
