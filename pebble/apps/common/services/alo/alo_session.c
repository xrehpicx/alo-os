/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include "alo_session.h"

#include "alo_crypto.h"

#include <string.h>

#include <pbl/util/size.h>

#define PART(_p)  {(_p), sizeof(_p)}
#define LABEL(_s) {(_s), sizeof(_s) - 1}

//! Handshakes of version 2 that one link gets without ever opening a session. They cost as much as
//! a pairing, and anybody near can ask.
#define MAX_HELLOS 8

static void prv_reply_version(struct alo_session_output *out, uint8_t version, uint8_t opcode,
                              const void *payload, size_t len) {
  out->reply_len =
      alo_wire_put_clear(out->reply, sizeof(out->reply), version, opcode, payload, len);
}

static void prv_reply(struct alo_session_output *out, uint8_t opcode, const void *payload,
                      size_t len) {
  prv_reply_version(out, ALO_PROTO_V1, opcode, payload, len);
}

static void prv_wipe_pairing(struct alo_session *s) {
  s->step = ALO_PAIR_IDLE;
  alo_crypto_wipe(s->priv, sizeof(s->priv));
  alo_crypto_wipe(s->shared, sizeof(s->shared));
  alo_crypto_wipe(s->pair_nonce, sizeof(s->pair_nonce));
  alo_crypto_wipe(s->transcript, sizeof(s->transcript));
  s->code = 0;
}

static void prv_wipe_challenge(struct alo_session *s) {
  s->challenged = 0;
  alo_crypto_wipe(s->next_proof, sizeof(s->next_proof));
  alo_crypto_wipe(s->next_to_watch, sizeof(s->next_to_watch));
  alo_crypto_wipe(s->next_from_watch, sizeof(s->next_from_watch));
}

void alo_session_close(struct alo_session *s) {
  s->open = false;
  s->version = 0;
  alo_crypto_wipe(s->to_watch, sizeof(s->to_watch));
  alo_crypto_wipe(s->from_watch, sizeof(s->from_watch));
}

void alo_session_reset(struct alo_session *s) {
  prv_wipe_pairing(s);
  prv_wipe_challenge(s);
  alo_session_close(s);
  s->hellos = 0;
}

void alo_session_abort_pairing(struct alo_session *s, enum alo_pair_abort_reason reason,
                               struct alo_session_output *out) {
  const uint8_t payload = (uint8_t)reason;

  memset(out, 0, sizeof(*out));
  if (s->step != ALO_PAIR_IDLE) {
    out->event = ALO_SESSION_PAIR_ENDED;
  }
  prv_wipe_pairing(s);
  prv_reply(out, ALO_OP_PAIR_ABORT, &payload, sizeof(payload));
}

// -------------------------------------------------------------------------------------------------
// Pairing

static void prv_pair_start(struct alo_session *s, const uint8_t *host_pub,
                           struct alo_session_output *out) {
  uint8_t payload[ALO_PUBKEY_LEN + ALO_HASH_LEN];

  memcpy(s->host_pub, host_pub, sizeof(s->host_pub));
  // The watch commits to its nonce before it sees the app's, so neither side can steer the code.
  const struct alo_bytes commitment[] = {
    LABEL("alo1 commit"), PART(s->watch_pub), PART(s->host_pub), PART(s->pair_nonce)
  };
  if (!alo_crypto_ecdh_keypair(s->priv, s->watch_pub) ||
      !alo_crypto_random(s->pair_nonce, sizeof(s->pair_nonce)) ||
      !alo_crypto_ecdh_shared(s->priv, s->host_pub, s->shared) ||
      !alo_crypto_sha256(commitment, PBL_ARRAY_SIZE(commitment), &payload[ALO_PUBKEY_LEN])) {
    alo_session_abort_pairing(s, ALO_PAIR_ABORT_FAILED, out);
    return;
  }
  alo_crypto_wipe(s->priv, sizeof(s->priv));
  memcpy(payload, s->watch_pub, sizeof(s->watch_pub));
  s->step = ALO_PAIR_WAIT_REVEAL;
  prv_reply(out, ALO_OP_PAIR_KEY, payload, sizeof(payload));
}

static void prv_pair_reveal(struct alo_session *s, const uint8_t *host_nonce,
                            struct alo_session_output *out) {
  uint8_t digest[ALO_HASH_LEN];
  const struct alo_bytes transcript[] = {
    LABEL("alo1 pair"),          PART(s->host_pub),   PART(s->watch_pub),
    {host_nonce, ALO_NONCE_LEN}, PART(s->pair_nonce),
  };
  const struct alo_bytes code[] = {LABEL("alo1 code"), PART(s->transcript)};

  if (!alo_crypto_sha256(transcript, PBL_ARRAY_SIZE(transcript), s->transcript) ||
      !alo_crypto_sha256(code, PBL_ARRAY_SIZE(code), digest)) {
    alo_session_abort_pairing(s, ALO_PAIR_ABORT_FAILED, out);
    return;
  }
  s->code = (((uint32_t)digest[0] << 24) | ((uint32_t)digest[1] << 16) |
             ((uint32_t)digest[2] << 8) | digest[3]) %
            1000000U;
  s->step = ALO_PAIR_WAIT_WEARER;
  out->event = ALO_SESSION_SHOW_CODE;
  prv_reply(out, ALO_OP_PAIR_REVEAL, s->pair_nonce, sizeof(s->pair_nonce));
}

//! What either side proves its agreement with, once its user said yes.
static bool prv_confirm_mac(struct alo_session *s, const char *who, uint8_t mac[ALO_HASH_LEN]) {
  uint8_t key[ALO_HASH_LEN];
  const struct alo_bytes parts[] = {{who, strlen(who)}, PART(s->transcript)};

  const bool ok = alo_crypto_hkdf(s->shared, sizeof(s->shared), s->transcript,
                                  sizeof(s->transcript), "alo1 confirm", key, sizeof(key)) &&
                  alo_crypto_hmac(key, sizeof(key), parts, PBL_ARRAY_SIZE(parts), mac);
  alo_crypto_wipe(key, sizeof(key));
  return ok;
}

void alo_session_answer(struct alo_session *s, bool accept, struct alo_session_output *out) {
  uint8_t mac[ALO_HASH_LEN];

  memset(out, 0, sizeof(*out));
  if (s->step != ALO_PAIR_WAIT_WEARER) {
    return;
  }
  if (!accept) {
    alo_session_abort_pairing(s, ALO_PAIR_ABORT_DECLINED, out);
    return;
  }
  if (!prv_confirm_mac(s, "watch", mac)) {
    alo_session_abort_pairing(s, ALO_PAIR_ABORT_FAILED, out);
    return;
  }
  s->step = ALO_PAIR_WAIT_FINISH;
  prv_reply(out, ALO_OP_PAIR_CONFIRM, mac, ALO_TAG_LEN);
}

static void prv_pair_finish(struct alo_session *s, const uint8_t *host_mac,
                            struct alo_session_output *out) {
  uint8_t mac[ALO_HASH_LEN];

  // The watch key comes out of the exchange and is never sent, so no peer can be handed the key of
  // another watch.
  if (!prv_confirm_mac(s, "host", mac) || !alo_crypto_equal(mac, host_mac, ALO_TAG_LEN) ||
      !alo_crypto_hkdf(s->shared, sizeof(s->shared), s->transcript, sizeof(s->transcript),
                       "alo1 key", out->new_key, sizeof(out->new_key))) {
    alo_crypto_wipe(out->new_key, sizeof(out->new_key));
    alo_session_abort_pairing(s, ALO_PAIR_ABORT_MISMATCH, out);
    return;
  }
  out->event = ALO_SESSION_PAIRED;
}

void alo_session_key_saved(struct alo_session *s, const uint8_t key[ALO_KEY_LEN], bool saved,
                           struct alo_session_output *out) {
  uint8_t mac[ALO_HASH_LEN];
  const struct alo_bytes parts[] = {LABEL("alo1 done"), PART(s->transcript)};

  memset(out, 0, sizeof(*out));
  if (!saved || !alo_crypto_hmac(key, ALO_KEY_LEN, parts, PBL_ARRAY_SIZE(parts), mac)) {
    alo_session_abort_pairing(s, ALO_PAIR_ABORT_FAILED, out);
    return;
  }
  prv_wipe_pairing(s);
  prv_reply(out, ALO_OP_PAIR_DONE, mac, ALO_TAG_LEN);
}

static void prv_handle_pairing(struct alo_session *s, uint8_t opcode, const uint8_t *payload,
                               size_t len, bool paired, bool locked,
                               struct alo_session_output *out) {
  if (opcode == ALO_OP_PAIR_ABORT) {
    if (s->step != ALO_PAIR_IDLE) {
      prv_wipe_pairing(s);
      out->event = ALO_SESSION_PAIR_ENDED;
    }
    return;
  }
  if (locked) {
    alo_session_abort_pairing(s, ALO_PAIR_ABORT_LOCKED, out);
    return;
  }
  if (paired) {
    alo_session_abort_pairing(s, ALO_PAIR_ABORT_ALREADY_PAIRED, out);
    return;
  }
  if (opcode == ALO_OP_PAIR_START && len == ALO_PUBKEY_LEN) {
    if (s->step == ALO_PAIR_WAIT_WEARER || s->step == ALO_PAIR_WAIT_FINISH) {
      // The code on screen belongs to another pairing: it is not swapped under the wearer's finger.
      const uint8_t reason = ALO_PAIR_ABORT_BUSY;
      prv_reply(out, ALO_OP_PAIR_ABORT, &reason, sizeof(reason));
      return;
    }
    prv_pair_start(s, payload, out);
  } else if (opcode == ALO_OP_PAIR_REVEAL && len == ALO_NONCE_LEN &&
             s->step == ALO_PAIR_WAIT_REVEAL) {
    prv_pair_reveal(s, payload, out);
  } else if (opcode == ALO_OP_PAIR_FINISH && len == ALO_TAG_LEN &&
             s->step == ALO_PAIR_WAIT_FINISH) {
    prv_pair_finish(s, payload, out);
  } else {
    alo_session_abort_pairing(s, ALO_PAIR_ABORT_MISMATCH, out);
  }
}

// -------------------------------------------------------------------------------------------------
// Opening a session

static void prv_auth_fail(struct alo_session *s, uint8_t version, enum alo_auth_fail_reason reason,
                          struct alo_session_output *out) {
  const uint8_t payload = (uint8_t)reason;

  prv_wipe_challenge(s);
  prv_reply_version(out, version, ALO_OP_AUTH_FAIL, &payload, sizeof(payload));
}

//! What the keys of a session are made of, and the names they are made with.
struct prv_schedule {
  uint8_t ikm[ALO_X25519_LEN + ALO_KEY_LEN];
  size_t ikm_len;
  uint8_t salt[ALO_HASH_LEN];
  const char *auth;
  const char *to_watch;
  const char *from_watch;
};
static_assert(2 * ALO_NONCE_LEN == ALO_HASH_LEN, "The salt of version 1 is its two nonces");

//! Derives the keys and both proofs. @param[out] watch_mac The one the watch sends.
static bool prv_derive(struct alo_session *s, const struct prv_schedule *k,
                       uint8_t watch_mac[ALO_HASH_LEN]) {
  uint8_t auth[ALO_HASH_LEN];
  uint8_t host_mac[ALO_HASH_LEN];

  const bool ok =
      alo_crypto_hkdf(k->ikm, k->ikm_len, k->salt, sizeof(k->salt), k->auth, auth, sizeof(auth)) &&
      alo_crypto_hkdf(k->ikm, k->ikm_len, k->salt, sizeof(k->salt), k->to_watch, s->next_to_watch,
                      sizeof(s->next_to_watch)) &&
      alo_crypto_hkdf(k->ikm, k->ikm_len, k->salt, sizeof(k->salt), k->from_watch,
                      s->next_from_watch, sizeof(s->next_from_watch)) &&
      alo_crypto_hmac(auth, sizeof(auth), &(struct alo_bytes)LABEL("watch"), 1, watch_mac) &&
      alo_crypto_hmac(auth, sizeof(auth), &(struct alo_bytes)LABEL("host"), 1, host_mac);
  alo_crypto_wipe(auth, sizeof(auth));
  if (ok) {
    memcpy(s->next_proof, host_mac, sizeof(s->next_proof));
  }
  alo_crypto_wipe(host_mac, sizeof(host_mac));
  return ok;
}

static void prv_auth_hello(struct alo_session *s, const uint8_t *host_nonce, const uint8_t *key,
                           struct alo_session_output *out) {
  struct prv_schedule k = {
    .ikm_len = ALO_KEY_LEN,
    .auth = "alo1 auth",
    .to_watch = "alo1 to watch",
    .from_watch = "alo1 from watch",
  };
  uint8_t watch_mac[ALO_HASH_LEN];
  uint8_t payload[ALO_NONCE_LEN + ALO_TAG_LEN];

  memcpy(k.ikm, key, ALO_KEY_LEN);
  memcpy(k.salt, host_nonce, ALO_NONCE_LEN);
  const bool ok =
      alo_crypto_random(&k.salt[ALO_NONCE_LEN], ALO_NONCE_LEN) && prv_derive(s, &k, watch_mac);
  alo_crypto_wipe(k.ikm, sizeof(k.ikm));
  if (!ok) {
    prv_auth_fail(s, ALO_PROTO_V1, ALO_AUTH_FAIL_PROOF, out);
    return;
  }
  s->challenged = ALO_PROTO_V1;
  memcpy(payload, &k.salt[ALO_NONCE_LEN], ALO_NONCE_LEN);
  memcpy(&payload[ALO_NONCE_LEN], watch_mac, ALO_TAG_LEN);
  prv_reply(out, ALO_OP_AUTH_CHALLENGE, payload, sizeof(payload));
}

//! Version 2: the keys also need a secret that both sides forget at once, so the watch key alone
//! opens nothing that was recorded before it was stolen.
static void prv_auth_hello_v2(struct alo_session *s, const uint8_t *hello, const uint8_t *key,
                              struct alo_session_output *out) {
  struct prv_schedule k = {
    .ikm_len = ALO_X25519_LEN + ALO_KEY_LEN,
    .auth = "alo2 auth",
    .to_watch = "alo2 to watch",
    .from_watch = "alo2 from watch",
  };
  const uint8_t *host_pub = &hello[ALO_NONCE_LEN];
  uint8_t priv[ALO_X25519_LEN];
  uint8_t watch_mac[ALO_HASH_LEN];
  uint8_t payload[ALO_NONCE_LEN + ALO_X25519_LEN + ALO_TAG_LEN];
  uint8_t *watch_nonce = payload;
  uint8_t *watch_pub = &payload[ALO_NONCE_LEN];
  const struct alo_bytes transcript[] = {
    LABEL("alo2 session"),      {hello, ALO_NONCE_LEN},      {watch_nonce, ALO_NONCE_LEN},
    {host_pub, ALO_X25519_LEN}, {watch_pub, ALO_X25519_LEN},
  };

  if (s->hellos >= MAX_HELLOS) {
    prv_auth_fail(s, ALO_PROTO_V2, ALO_AUTH_FAIL_WAIT, out);
    return;
  }
  s->hellos++;

  const bool ok = alo_crypto_random(watch_nonce, ALO_NONCE_LEN) &&
                  alo_crypto_x25519_keypair(priv, watch_pub) &&
                  alo_crypto_x25519_shared(priv, host_pub, k.ikm) &&
                  alo_crypto_sha256(transcript, PBL_ARRAY_SIZE(transcript), k.salt);
  alo_crypto_wipe(priv, sizeof(priv));
  memcpy(&k.ikm[ALO_X25519_LEN], key, ALO_KEY_LEN);
  const bool derived = ok && prv_derive(s, &k, watch_mac);
  alo_crypto_wipe(k.ikm, sizeof(k.ikm));
  if (!derived) {
    prv_auth_fail(s, ALO_PROTO_V2, ALO_AUTH_FAIL_PROOF, out);
    return;
  }
  s->challenged = ALO_PROTO_V2;
  memcpy(&payload[ALO_NONCE_LEN + ALO_X25519_LEN], watch_mac, ALO_TAG_LEN);
  prv_reply_version(out, ALO_PROTO_V2, ALO_OP_AUTH_CHALLENGE, payload, sizeof(payload));
}

static void prv_auth_proof(struct alo_session *s, const uint8_t *proof,
                           struct alo_session_output *out) {
  if (!alo_crypto_equal(proof, s->next_proof, sizeof(s->next_proof))) {
    prv_auth_fail(s, s->challenged, ALO_AUTH_FAIL_PROOF, out);
    return;
  }
  memcpy(s->to_watch, s->next_to_watch, sizeof(s->to_watch));
  memcpy(s->from_watch, s->next_from_watch, sizeof(s->from_watch));
  memset(s->rx_counter, 0, sizeof(s->rx_counter));
  memset(s->tx_counter, 0, sizeof(s->tx_counter));
  s->version = s->challenged;
  s->open = true;
  s->hellos = 0;
  prv_wipe_challenge(s);
  out->event = ALO_SESSION_OPENED;
}

static void prv_handle_auth(struct alo_session *s, uint8_t version, uint8_t opcode,
                            const uint8_t *payload, size_t len, const uint8_t *key,
                            struct alo_session_output *out) {
  if (key == nullptr) {
    prv_auth_fail(s, version, ALO_AUTH_FAIL_NOT_PAIRED, out);
  } else if (version == ALO_PROTO_V1 && opcode == ALO_OP_AUTH_HELLO && len == ALO_NONCE_LEN) {
    prv_auth_hello(s, payload, key, out);
  } else if (version == ALO_PROTO_V2 && opcode == ALO_OP_AUTH_HELLO &&
             len == ALO_NONCE_LEN + ALO_X25519_LEN) {
    prv_auth_hello_v2(s, payload, key, out);
  } else if (opcode == ALO_OP_AUTH_PROOF && len == ALO_TAG_LEN && s->challenged == version) {
    prv_auth_proof(s, payload, out);
  } else {
    prv_auth_fail(s, version, ALO_AUTH_FAIL_PROOF, out);
  }
}

void alo_session_handle_clear(struct alo_session *s, const uint8_t *frame, size_t len,
                              const uint8_t *key, bool locked, struct alo_session_output *out) {
  uint8_t version;
  uint8_t opcode;
  const uint8_t *payload;
  size_t payload_len;

  memset(out, 0, sizeof(*out));
  if (len >= ALO_CLEAR_HEADER_LEN && (frame[0] < ALO_PROTO_OLDEST || frame[0] > ALO_PROTO_NEWEST)) {
    prv_auth_fail(s, ALO_PROTO_OLDEST, ALO_AUTH_FAIL_VERSION, out);
    return;
  }
  if (!alo_wire_get_clear(frame, len, &version, &opcode, &payload, &payload_len)) {
    return;
  }
  if (opcode >= ALO_OP_PAIR_START && opcode <= ALO_OP_PAIR_ABORT) {
    if (version != ALO_PROTO_V1) {
      alo_session_abort_pairing(s, ALO_PAIR_ABORT_VERSION, out);
      return;
    }
    prv_handle_pairing(s, opcode, payload, payload_len, key != nullptr, locked, out);
  } else if (opcode >= ALO_OP_AUTH_HELLO && opcode <= ALO_OP_AUTH_FAIL) {
    prv_handle_auth(s, version, opcode, payload, payload_len, key, out);
  }
  // Anything else, a command above all, is worth nothing in the clear.
}

// -------------------------------------------------------------------------------------------------
// The open session

size_t alo_session_seal(struct alo_session *s, enum alo_channel channel, uint8_t *frame,
                        size_t len) {
  uint8_t nonce[ALO_GCM_NONCE_LEN];

  if (!s->open || len == 0 || len > ALO_PLAIN_MAX) {
    return 0;
  }
  if (s->tx_counter[channel] == UINT32_MAX) {
    // A nonce must never be used twice.
    alo_session_close(s);
    return 0;
  }
  const uint32_t counter = ++s->tx_counter[channel];
  alo_wire_put_sealed_header(frame, s->version, counter);
  alo_wire_nonce(nonce, ALO_DIR_FROM_WATCH, channel, counter);
  uint8_t *data = &frame[ALO_SEALED_HEADER_LEN];
  if (!alo_crypto_seal(s->from_watch, nonce, frame, ALO_SEALED_HEADER_LEN, data, len, &data[len])) {
    alo_crypto_wipe(data, len);
    return 0;
  }
  return ALO_SEALED_OVERHEAD + len;
}

uint8_t *alo_session_open(struct alo_session *s, enum alo_channel channel, uint8_t *frame,
                          size_t len, size_t *plain_len, uint32_t *counter) {
  uint8_t nonce[ALO_GCM_NONCE_LEN];

  if (!s->open || !alo_wire_get_sealed_header(frame, len, s->version, counter) ||
      *counter <= s->rx_counter[channel]) {
    return nullptr;
  }
  uint8_t *data = &frame[ALO_SEALED_HEADER_LEN];
  *plain_len = len - ALO_SEALED_OVERHEAD;
  alo_wire_nonce(nonce, ALO_DIR_TO_WATCH, channel, *counter);
  if (!alo_crypto_open(s->to_watch, nonce, frame, ALO_SEALED_HEADER_LEN, data, *plain_len,
                       &data[*plain_len])) {
    return nullptr;
  }
  s->rx_counter[channel] = *counter;
  return data;
}
