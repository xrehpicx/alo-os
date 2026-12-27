/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <pbl/kernel/compiler.h>

#include <pebble/services/alo/alo_wire.h>

#define ALO_MAX_EVENTS 16

//! What survives a restart. Bump ALO_STORE_VERSION when its layout changes.
struct PBL_PACKED alo_store_state {
  uint8_t version;
  uint8_t paired;
  uint8_t locked;
  uint8_t ghost;
  uint8_t welcomed;      //!< The first boot prompt was shown.
  uint8_t watchface_mic; //!< The wearer lets watchfaces use the microphone.
  uint8_t gatt_revision; //!< Services the phone was told about, see alo_gatt.c.
  uint8_t raise_off;     //!< Bringing the watch to the mouth records nothing.
  uint32_t lock_epoch;
  uint32_t next_event_id;
  uint8_t key[ALO_KEY_LEN];
};

#define ALO_STORE_VERSION 1

enum alo_store_result {
  ALO_STORE_OK,
  ALO_STORE_EMPTY,      //!< Nothing was ever saved, or it was erased.
  ALO_STORE_UNREADABLE, //!< There is something, but it cannot be trusted.
};

enum alo_store_result alo_store_load(struct alo_store_state *state);
bool alo_store_save(const struct alo_store_state *state);

//! @return How many events were read into `events`, which has room for ALO_MAX_EVENTS.
uint8_t alo_store_load_events(struct alo_event *events);
bool alo_store_save_events(const struct alo_event *events, uint8_t count);

//! Overwrites the key in flash, then removes the file.
bool alo_store_erase(void);
