/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pebble/services/alo/alo_wire.h>

//! Pairing and sessions: who may talk to the watch, and the encryption of what is said. It only
//! turns frames into frames. Its caller serializes the calls, sends what it returns and keeps the
//! key.

enum alo_pair_step {
  ALO_PAIR_IDLE,
  ALO_PAIR_WAIT_REVEAL, //!< The keys were exchanged.
  ALO_PAIR_WAIT_WEARER, //!< The code is on both screens.
  ALO_PAIR_WAIT_FINISH, //!< The wearer confirmed; the app is to agree.
};

struct alo_session {
  // Pairing
  enum alo_pair_step step;
  uint8_t priv[ALO_KEY_LEN];
  uint8_t host_pub[ALO_PUBKEY_LEN];
  uint8_t watch_pub[ALO_PUBKEY_LEN];
  uint8_t pair_nonce[ALO_NONCE_LEN];
  uint8_t transcript[ALO_HASH_LEN];
  uint8_t shared[ALO_KEY_LEN];
  uint32_t code;

  // Opening a session. The open one keeps working until another proves itself.
  uint8_t hellos;     //!< Since the link came up or a session opened: each costs the battery.
  uint8_t challenged; //!< Version of the session being opened, 0 for none.
  uint8_t next_proof[ALO_TAG_LEN];
  uint8_t next_to_watch[ALO_SESSION_KEY_LEN];
  uint8_t next_from_watch[ALO_SESSION_KEY_LEN];

  // The open session
  bool open;
  uint8_t version; //!< ALO_PROTO_V1 or ALO_PROTO_V2, once open.
  uint8_t to_watch[ALO_SESSION_KEY_LEN];
  uint8_t from_watch[ALO_SESSION_KEY_LEN];
  uint32_t rx_counter[ALO_CHANNEL_ENSO + 1];
  uint32_t tx_counter[ALO_CHANNEL_ENSO + 1];
};

//! What a clear frame led to, beyond the reply.
enum alo_session_event {
  ALO_SESSION_NONE,
  ALO_SESSION_SHOW_CODE,  //!< Ask the wearer to compare `code`.
  ALO_SESSION_PAIR_ENDED, //!< The app gave up, or something did not match: drop the prompt.
  ALO_SESSION_PAIRED,     //!< Save `new_key`, then call alo_session_key_saved().
  ALO_SESSION_OPENED,
};

struct alo_session_output {
  enum alo_session_event event;
  uint8_t new_key[ALO_KEY_LEN];
  size_t reply_len; //!< 0 for no reply.
  uint8_t reply[ALO_CLEAR_HEADER_LEN + ALO_PUBKEY_LEN + ALO_HASH_LEN];
};

//! Forgets everything, e.g. when the link is lost.
void alo_session_reset(struct alo_session *s);

//! Ends the open session and keeps nothing of it.
void alo_session_close(struct alo_session *s);

//! Handles a clear frame.
//! @param key The watch key, or nullptr if the watch is not paired.
//! @param locked Whether a Privacy Lock is on: nothing can pair then.
void alo_session_handle_clear(struct alo_session *s, const uint8_t *frame, size_t len,
                              const uint8_t *key, bool locked, struct alo_session_output *out);

//! The wearer answered the prompt.
void alo_session_answer(struct alo_session *s, bool accept, struct alo_session_output *out);

//! Ends a pairing for `reason`.
void alo_session_abort_pairing(struct alo_session *s, enum alo_pair_abort_reason reason,
                               struct alo_session_output *out);

//! Tells the app that the watch key is saved, or could not be.
void alo_session_key_saved(struct alo_session *s, const uint8_t key[ALO_KEY_LEN], bool saved,
                           struct alo_session_output *out);

//! Whether the open session has forward secrecy, and the messages of version 2.
static inline bool alo_session_is_v2(const struct alo_session *s) {
  return s->open && s->version >= ALO_PROTO_V2;
}

//! Encrypts `len` bytes at `frame + ALO_SEALED_HEADER_LEN`, in place.
//! @return Length of the frame, 0 without a session.
size_t alo_session_seal(struct alo_session *s, enum alo_channel channel, uint8_t *frame,
                        size_t len);

//! Decrypts a frame in place. Refuses one that was seen before.
//! @return The plaintext within `frame`, or nullptr.
uint8_t *alo_session_open(struct alo_session *s, enum alo_channel channel, uint8_t *frame,
                          size_t len, size_t *plain_len, uint32_t *counter);
