/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pebble/services/alo/alo.h>

// alo.c, for the GATT service. All on the Bluetooth host task.

enum alo_write_result {
  ALO_WRITE_OK,
  ALO_WRITE_MALFORMED,
  ALO_WRITE_NO_SESSION, //!< Sealed, but no session is open or the frame is not genuine.
  ALO_WRITE_NEEDS_BOND, //!< Pairing needs an encrypted link to a bonded phone.
};

//! @param bonded_link Whether the link is encrypted and with the bonded phone.
//! @param wait Whether to refuse a session for now, as the phone may be about to come back.
enum alo_write_result alo__handle_control(uint8_t *frame, size_t len, bool bonded_link, bool wait);
enum alo_write_result alo__handle_enso(uint8_t *frame, size_t len);
void alo__handle_disconnected(void);
void alo__fill_info(struct alo_info *info);
//! With CONFIG_SERVICE_ALO_TEST_RESET only.
void alo__test_reset(void);
//! The code on the pairing prompt, 0 without one.
uint32_t alo__get_code(void);

//! Whether the bonded phone still has to be told that the watch has new services.
bool alo__services_are_news(void);
void alo__services_were_told(void);

// alo.c, for the audio.

//! Encrypts and sends an audio packet. @return 0, or -ENOMEM to try again later.
int alo__send_audio(const uint8_t *packet, size_t len);
//! The microphone was taken away.
void alo__audio_interrupted(void);

// alo_gatt.c

//! Sends a frame on Control or Audio. @return 0, -ENOMEM when there is no buffer for it now.
int alo_gatt_notify(enum alo_channel channel, const uint8_t *frame, size_t len);
//! Keeps the link fast while audio flows.
void alo_gatt_set_fast(bool fast);

// alo_audio.c

bool alo_audio_start(uint16_t stream_id, struct alo_record_state *state);
//! @param flush Whether to send what is left, or to wipe it.
void alo_audio_stop(bool flush);
//! Sequence number of the next frame.
uint32_t alo_audio_next_seq(void);
