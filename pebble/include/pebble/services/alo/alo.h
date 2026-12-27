/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <pbl/wire/wire.h>

#include <pebble/services/alo/alo_wire.h>

/**
 * @defgroup services_alo alo
 * @ingroup services
 * @brief The direct link to the alo app, over a GATT service of its own.
 *
 * It shares the Bluetooth connection with the Pebble app and does not touch what the Pebble app
 * uses. The protocol is specified in docs/alo-ble-protocol.md.
 *
 * Two states protect the wearer, and both survive a restart:
 * - Privacy Lock: no microphone for anyone, no Enso Day, no pairing. The watch can turn it on, only
 *   the alo app can turn it off. Whatever cannot be read counts as locked.
 * - Ghost Mode: nothing is recorded.
 *
 * The functions may be called from any task but the Bluetooth host's, unless they say otherwise.
 * @{
 */

/** @brief Published, with no data, when anything below may have changed. */
PBL_WIRE_CHANNEL_DECLARE(alo_chan);

enum alo_error {
  ALO_OK = 0,
  ALO_ERR_LOCKED,
  ALO_ERR_GHOST,
  ALO_ERR_NOT_PAIRED,
  ALO_ERR_NOT_CONNECTED,
  ALO_ERR_NOT_ENGAGED, /**< Nobody touched the watch lately. */
  ALO_ERR_MIC,         /**< The microphone is in use, or did not start. */
  ALO_ERR_FAILED,      /**< It could not be saved. */
};

/** @brief Load the state. Until then the watch counts as locked. */
void alo_init(void);

bool alo_is_locked(void);
bool alo_is_ghost(void);
bool alo_is_paired(void);
/** @brief Whether the alo app has a session open. */
bool alo_is_connected(void);
bool alo_is_recording(void);
/** @brief Whether anyone but dictation may use the microphone now. */
bool alo_allows_recording(void);
/** @brief Whether anyone at all may use the microphone now. */
bool alo_allows_microphone(void);

/** @brief ALO_PHONE_* flags the app last sent; 0 without a session or while locked. */
uint16_t alo_get_phone_state(void);

/** @return false without a day to show: none was sent, it is of another day, stale, or the watch is
 * locked. Only the time is shown then. */
bool alo_get_enso(struct alo_enso *enso);

/** @brief Turn the Privacy Lock on. Takes effect at once; there is no way back from the watch. */
enum alo_error alo_lock(void);

enum alo_error alo_set_ghost(bool ghost);

/** @brief Keep a moment. Without a session it is sent later. */
enum alo_error alo_mark(enum alo_event_source source);

/** @brief Have the phone forget the last minute. Works while locked. */
enum alo_error alo_strike_that(enum alo_event_source source);

/** @brief Stop what the app is answering. */
enum alo_error alo_ask_stop(enum alo_event_source source);

/**
 * @brief Stream the microphone to the alo app.
 *
 * Only right after the wearer did something on the watch: there is no way to start it from the
 * phone. The recording bar is over everything on the screen until it stops.
 */
enum alo_error alo_record_start(void);
void alo_record_stop(enum alo_record_reason reason);

/** @brief Let the alo app ask to pair again after it was declined repeatedly. */
void alo_invite_pairing(void);
/** @brief Whether the alo app may ask to pair now. */
bool alo_can_pair(void);
/** @brief Answer the pairing prompt. */
void alo_answer_pairing(bool accept);
/** @brief Forget the alo app, unless the watch is locked. */
enum alo_error alo_unpair(void);

/** @brief Whether the wearer lets watchfaces use the microphone. Off by default. */
bool alo_watchface_mic_is_enabled(void);
void alo_watchface_mic_set_enabled(bool enabled);

/** @} */
