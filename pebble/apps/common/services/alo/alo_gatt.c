/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! The alo GATT service. It sits after every service the watch already had, whose handles bonded
//! phones cache, and shares nothing with PPoGATT but the connection.

#include "alo_private.h"

#include <errno.h>
#include <string.h>

#include <pbl/bluetooth/bond.h>
#include <pbl/bluetooth/gatts.h>
#include <pbl/bluetooth/responsiveness.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/math.h>

#include <host/ble_gap.h>
#include <host/ble_gatt.h>
#include <host/ble_hs.h>
#include <host/ble_uuid.h>
#include <os/os_mbuf.h>
#include <pebble/services/bluetooth/link.h>
#include <services/gatt/ble_svc_gatt.h>

PBL_LOG_MODULE_DECLARE(service_alo, CONFIG_SERVICE_ALO_LOG_LEVEL);

#define ALO_UUID128_INIT(_id)                                           \
  {                                                                     \
    .u = {.type = BLE_UUID_TYPE_128}, .value = {ALO_UUID128_BYTES(_id)} \
  }

static const ble_uuid128_t s_service_uuid = ALO_UUID128_INIT(ALO_UUID_SERVICE);
static const ble_uuid128_t s_control_uuid = ALO_UUID128_INIT(ALO_UUID_CONTROL);
static const ble_uuid128_t s_audio_uuid = ALO_UUID128_INIT(ALO_UUID_AUDIO);
static const ble_uuid128_t s_enso_uuid = ALO_UUID128_INIT(ALO_UUID_ENSO);
static const ble_uuid128_t s_info_uuid = ALO_UUID128_INIT(ALO_UUID_INFO);

//! How long the phone has to come back before another device gets a session.
#define GUEST_WAIT_MS 30000
//! How long that device then keeps the connection, before the phone gets another chance.
#define GUEST_SESSION_MS (10 * 60 * 1000)
//! For the refusal to get out before the connection ends.
#define GUEST_REFUSED_MS 500

static uint16_t s_control_handle;
static uint16_t s_audio_handle;
static uint16_t s_info_handle;
static struct pbl_bt_responsiveness_req s_fast_req;

static void prv_guest_timeout(struct pbl_work *work);
static PBL_DELAYED_WORK_DEFINE(s_guest_work, prv_guest_timeout);
static bool s_is_guest;
static uint64_t s_phone_turn_until_ms;

static bool prv_is_bonded_link(uint16_t conn_handle) {
  struct ble_gap_conn_desc desc;

  return ble_gap_conn_find(conn_handle, &desc) == 0 && desc.sec_state.encrypted &&
         pbl_bt_bond_get(&desc.peer_id_addr, nullptr) == 0;
}

static int prv_access_write(uint16_t conn_handle, uint16_t attr_handle,
                            struct ble_gatt_access_ctxt *ctxt, void *arg) {
  uint8_t frame[ALO_FRAME_MAX];
  uint16_t len = 0;
  enum alo_write_result result;

  if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
    return BLE_ATT_ERR_READ_NOT_PERMITTED;
  }
  if (ble_att_mtu(conn_handle) < ALO_MIN_MTU) {
    return BLE_ATT_ERR_INSUFFICIENT_RES; // The answers would not fit.
  }
  if (OS_MBUF_PKTLEN(ctxt->om) > sizeof(frame)) {
    return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
  }
  if (ble_hs_mbuf_to_flat(ctxt->om, frame, sizeof(frame), &len) != 0) {
    return BLE_ATT_ERR_UNLIKELY;
  }

  if (attr_handle == s_control_handle) {
    const bool bonded = prv_is_bonded_link(conn_handle);
    const bool wait =
        !bonded && pbl_bt_bond_count() > 0U && pbl_uptime_ms() < s_phone_turn_until_ms;

    result = alo__handle_control(frame, len, bonded, wait);
    if (wait) {
      // Waiting with the only connection in hand would keep the phone out.
      pbl_delayed_work_reschedule(&pbl_sys_workq, &s_guest_work, PBL_MSEC(GUEST_REFUSED_MS));
    } else if (!bonded && !s_is_guest && pbl_bt_bond_count() > 0U && alo_is_connected()) {
      s_is_guest = true;
      pbl_delayed_work_reschedule(&pbl_sys_workq, &s_guest_work, PBL_MSEC(GUEST_SESSION_MS));
    }
  } else {
    result = alo__handle_enso(frame, len);
  }
  switch (result) {
    case ALO_WRITE_OK:
      return 0;
    case ALO_WRITE_MALFORMED:
      return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    case ALO_WRITE_NEEDS_BOND:
      return BLE_ATT_ERR_INSUFFICIENT_AUTHEN; // iOS and macOS then ask the user to pair.
    case ALO_WRITE_NO_SESSION:
    default:
      return ALO_ATT_ERR_NO_SESSION;
  }
}

static int prv_access_notify_only(uint16_t conn_handle, uint16_t attr_handle,
                                  struct ble_gatt_access_ctxt *ctxt, void *arg) {
  return BLE_ATT_ERR_READ_NOT_PERMITTED;
}

static int prv_access_info(uint16_t conn_handle, uint16_t attr_handle,
                           struct ble_gatt_access_ctxt *ctxt, void *arg) {
  uint8_t value[ALO_INFO_LEN];
  struct alo_info info;

  if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) {
    return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
  }
  alo__fill_info(&info);
  const size_t len = alo_wire_put_info(value, &info);
  return os_mbuf_append(ctxt->om, value, (uint16_t)len) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

// The watch keeps a single bond, the phone's, and a Mac or an iPad that bonded would take its
// place. So the link needs no encryption of its own here: every frame that says or does something
// is sealed with the watch key. Pairing, which makes that key, does need the bond: see
// prv_access_write().
static const struct ble_gatt_svc_def s_alo_svc[] = {
  {
    .type = BLE_GATT_SVC_TYPE_PRIMARY,
    .uuid = &s_service_uuid.u,
    .characteristics =
        (struct ble_gatt_chr_def[]){
          {
            .uuid = &s_control_uuid.u,
            .access_cb = prv_access_write,
            .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY,
            .val_handle = &s_control_handle,
          },
          {
            .uuid = &s_audio_uuid.u,
            .access_cb = prv_access_notify_only,
            .flags = BLE_GATT_CHR_F_NOTIFY,
            .val_handle = &s_audio_handle,
          },
          {
            .uuid = &s_enso_uuid.u,
            .access_cb = prv_access_write,
            .flags = BLE_GATT_CHR_F_WRITE,
          },
          {
            .uuid = &s_info_uuid.u,
            .access_cb = prv_access_info,
            .flags = BLE_GATT_CHR_F_READ,
            .val_handle = &s_info_handle,
          },
          {
            0,
          },
        },
  },
  {
    0,
  },
};

//! A phone that bonded with the stock firmware remembers a watch without this service. It is told
//! once, and only of the handles that are new, so that it keeps what it knows of the others.
static void prv_tell_services_changed(void) {
  uint16_t first_handle;

  if (alo__services_are_news() && ble_gatts_find_svc(&s_service_uuid.u, &first_handle) == 0) {
    ble_svc_gatt_changed(first_handle, s_info_handle);
  }
}

static bool prv_is_service_changed(uint16_t attr_handle) {
  uint16_t handle;

  return ble_gatts_find_chr(BLE_UUID16_DECLARE(BLE_GATT_SVC_UUID16),
                            BLE_UUID16_DECLARE(BLE_SVC_GATT_CHR_SERVICE_CHANGED_UUID16), nullptr,
                            &handle) == 0 &&
         handle == attr_handle;
}

// -------------------------------------------------------------------------------------------------
// Devices of the user other than the bonded phone. The watch has one connection, and the phone's
// comes first: it carries the notifications.

static void prv_guest_timeout(struct pbl_work *work) {
  const uint16_t conn_handle = bt_link_get_conn_handle();

  if (conn_handle != BLE_HS_CONN_HANDLE_NONE && !prv_is_bonded_link(conn_handle)) {
    PBL_LOG_DBG("Giving the phone its turn");
    (void)ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
  }
}

static void prv_handle_disconnect(const struct ble_gap_event *event) {
  if (s_is_guest || event->disconnect.conn.sec_state.encrypted) {
    s_phone_turn_until_ms = pbl_uptime_ms() + GUEST_WAIT_MS;
  }
  // Out of range, that is. A phone that turned Bluetooth off, or a watch that did, said goodbye.
  const bool left_behind = event->disconnect.conn.sec_state.encrypted &&
                           event->disconnect.reason == BLE_HS_HCI_ERR(BLE_ERR_CONN_SPVN_TMO);
  s_is_guest = false;
  pbl_delayed_work_cancel(&s_guest_work);
  alo__handle_disconnected(left_behind);
}

static int prv_gap_event(struct ble_gap_event *event, void *arg) {
  switch (event->type) {
    case BLE_GAP_EVENT_DISCONNECT:
      prv_handle_disconnect(event);
      break;
    case BLE_GAP_EVENT_ENC_CHANGE:
      if (event->enc_change.status == 0) {
        alo_sense_link(true, false);
      }
      break;
    case BLE_GAP_EVENT_SUBSCRIBE:
      // Also when the subscription of a bonded phone is restored.
      if (event->subscribe.cur_indicate && prv_is_service_changed(event->subscribe.attr_handle)) {
        prv_tell_services_changed();
      }
      break;
    case BLE_GAP_EVENT_NOTIFY_TX:
      if (event->notify_tx.indication && event->notify_tx.status == BLE_HS_EDONE &&
          alo__services_are_news() && prv_is_service_changed(event->notify_tx.attr_handle)) {
        alo__services_were_told();
      }
      break;
    default:
      break;
  }
  return 0;
}

static struct ble_gap_event_listener s_listener;

static int prv_add(void) {
  int rc;

  rc = pbl_bt_gatts_add(s_alo_svc);
  if (rc != 0) {
    PBL_LOG_ERR("Failed to add the alo service: %d", rc);
    return rc;
  }
  // Listeners outlive the services, which are added each time the stack starts.
  rc = ble_gap_event_listener_register(&s_listener, prv_gap_event, nullptr);
  return (rc == 0 || rc == BLE_HS_EALREADY) ? 0 : -EIO;
}

PBL_BT_GATTS_SERVICE_DEFINE(alo, 90, prv_add);

size_t alo_gatt_max_frame(void) {
  const uint16_t conn_handle = bt_link_get_conn_handle();
  const uint16_t mtu = (conn_handle == BLE_HS_CONN_HANDLE_NONE) ? 0 : ble_att_mtu(conn_handle);

  return PBL_CLAMP((size_t)mtu, (size_t)ALO_MIN_MTU, (size_t)ALO_FRAME_MAX + 3U) - 3U;
}

int alo_gatt_notify(enum alo_channel channel, const uint8_t *frame, size_t len) {
  const uint16_t conn_handle = bt_link_get_conn_handle();
  const uint16_t attr_handle = (channel == ALO_CHANNEL_AUDIO) ? s_audio_handle : s_control_handle;

  if (conn_handle == BLE_HS_CONN_HANDLE_NONE) {
    return -ENOTCONN;
  }
  // Longer ones would be cut without a word.
  if (len + 3U > ble_att_mtu(conn_handle)) {
    PBL_LOG_ERR("The link takes no frame of %u bytes", (unsigned int)len);
    return -EMSGSIZE;
  }
  return pbl_bt_gatts_notify(conn_handle, attr_handle, frame, (uint16_t)len);
}

void alo_gatt_set_fast(bool fast) {
  const uint16_t conn_handle = bt_link_get_conn_handle();

  if (conn_handle != BLE_HS_CONN_HANDLE_NONE) {
    pbl_bt_responsiveness_request(conn_handle, &s_fast_req,
                                  fast ? PBL_BT_RESPONSE_TIME_MIN : PBL_BT_RESPONSE_TIME_MAX,
                                  PBL_BT_RESPONSE_TIME_FOREVER);
  }
}
