/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! Pairing, sessions and who gets in, against an app played by this file. The values that are fixed
//! here come from the Python client of the integration tests, which shares no code with the watch;
//! docs/alo-ble-protocol.md has the same ones.

#include <stdlib.h>
#include <string.h>

#include <pbl/drivers/rng.h>
#include <pbl/util/size.h>

#include <pbl_test.h>
#include <services/alo/alo_crypto.h>
#include <services/alo/alo_session.h>

const struct pbl_rng *const RNG = nullptr;

// Each byte read is one more than the last: 0x20, 0x21...
static bool s_counting;
static uint8_t s_next;
static int s_rng_error;

int pbl_rng_read(const struct pbl_rng *rng, void *buf, size_t len) {
  uint8_t *p = buf;
  for (size_t i = 0; i < len; i++) {
    p[i] = s_counting ? s_next++ : (uint8_t)rand();
  }
  return s_rng_error;
}

void *pbl_calloc(size_t count, size_t size) {
  return calloc(count, size);
}

void pbl_free(void *ptr) {
  free(ptr);
}

static struct alo_session s_watch;
static struct alo_session_output s_out;

struct app {
  uint8_t priv[ALO_KEY_LEN];
  uint8_t pub[ALO_PUBKEY_LEN];
  uint8_t nonce[ALO_NONCE_LEN];
  uint8_t shared[ALO_KEY_LEN];
  uint8_t transcript[ALO_HASH_LEN];
  uint32_t code;
};
static struct app s_app;

static uint8_t s_key[ALO_KEY_LEN];

PBL_TEST_SETUP(alo_session) {
  srand(1);
  s_counting = false;
  s_rng_error = 0;
  memset(&s_watch, 0, sizeof(s_watch));
  memset(&s_app, 0, sizeof(s_app));
  for (size_t i = 0; i < sizeof(s_key); i++) {
    s_key[i] = (uint8_t)i;
  }
}

PBL_TEST_TEARDOWN(alo_session) {
}

static void prv_send_version(uint8_t version, uint8_t opcode, const void *payload, size_t len,
                             const uint8_t *key, bool locked) {
  uint8_t frame[ALO_FRAME_MAX];
  const size_t frame_len = alo_wire_put_clear(frame, sizeof(frame), version, opcode, payload, len);
  alo_session_handle_clear(&s_watch, frame, frame_len, key, locked, &s_out);
}

static void prv_send(uint8_t opcode, const void *payload, size_t len, const uint8_t *key,
                     bool locked) {
  prv_send_version(ALO_PROTO_V1, opcode, payload, len, key, locked);
}

static const uint8_t *prv_reply_version(uint8_t wanted_version, uint8_t wanted, size_t wanted_len) {
  uint8_t version;
  uint8_t opcode;
  const uint8_t *payload;
  size_t len;

  pbl_test_assert(
      alo_wire_get_clear(s_out.reply, s_out.reply_len, &version, &opcode, &payload, &len));
  pbl_test_assert_eq(version, wanted_version);
  pbl_test_assert_eq(opcode, wanted);
  pbl_test_assert_eq(len, wanted_len);
  return payload;
}

static const uint8_t *prv_reply(uint8_t wanted, size_t wanted_len) {
  return prv_reply_version(ALO_PROTO_V1, wanted, wanted_len);
}

static void prv_hash(const char *label, const struct alo_bytes *parts, size_t count,
                     uint8_t out[ALO_HASH_LEN]) {
  struct alo_bytes all[6] = {{label, strlen(label)}};
  memcpy(&all[1], parts, count * sizeof(*parts));
  pbl_test_assert(alo_crypto_sha256(all, count + 1, out));
}

// The app's side of a pairing, up to the code.
static void prv_pair_to_code(void) {
  uint8_t watch_pub[ALO_PUBKEY_LEN];
  uint8_t commitment[ALO_HASH_LEN];
  uint8_t check[ALO_HASH_LEN];

  pbl_test_assert(alo_crypto_ecdh_keypair(s_app.priv, s_app.pub));
  prv_send(ALO_OP_PAIR_START, s_app.pub, sizeof(s_app.pub), nullptr, false);
  const uint8_t *payload = prv_reply(ALO_OP_PAIR_KEY, ALO_PUBKEY_LEN + ALO_HASH_LEN);
  memcpy(watch_pub, payload, sizeof(watch_pub));
  memcpy(commitment, &payload[ALO_PUBKEY_LEN], sizeof(commitment));
  pbl_test_assert_eq(s_out.event, ALO_SESSION_NONE);

  memset(s_app.nonce, 0x77, sizeof(s_app.nonce));
  prv_send(ALO_OP_PAIR_REVEAL, s_app.nonce, sizeof(s_app.nonce), nullptr, false);
  const uint8_t *watch_nonce = prv_reply(ALO_OP_PAIR_REVEAL, ALO_NONCE_LEN);
  pbl_test_assert_eq(s_out.event, ALO_SESSION_SHOW_CODE);

  prv_hash("alo1 commit",
           (struct alo_bytes[]){
             {watch_pub, sizeof(watch_pub)},
             {s_app.pub, sizeof(s_app.pub)},
             {watch_nonce, ALO_NONCE_LEN}
           },
           3, check);
  pbl_test_assert_mem_eq(check, commitment, sizeof(check));
  prv_hash("alo1 pair",
           (struct alo_bytes[]){
             {s_app.pub, sizeof(s_app.pub)},
             {watch_pub, sizeof(watch_pub)},
             {s_app.nonce, ALO_NONCE_LEN},
             {watch_nonce, ALO_NONCE_LEN}
           },
           4, s_app.transcript);
  prv_hash("alo1 code", (struct alo_bytes[]){{s_app.transcript, sizeof(s_app.transcript)}}, 1,
           check);
  s_app.code = (((uint32_t)check[0] << 24) | ((uint32_t)check[1] << 16) |
                ((uint32_t)check[2] << 8) | check[3]) %
               1000000U;
  pbl_test_assert(alo_crypto_ecdh_shared(s_app.priv, watch_pub, s_app.shared));
}

static void prv_app_hkdf(const char *info, uint8_t out[ALO_KEY_LEN]) {
  pbl_test_assert(alo_crypto_hkdf(s_app.shared, sizeof(s_app.shared), s_app.transcript,
                                  sizeof(s_app.transcript), info, out, ALO_KEY_LEN));
}

static void prv_app_proof(uint8_t mac[ALO_HASH_LEN]) {
  uint8_t confirm[ALO_KEY_LEN];
  prv_app_hkdf("alo1 confirm", confirm);
  pbl_test_assert(alo_crypto_hmac(
      confirm, sizeof(confirm),
      (struct alo_bytes[]){{"host", 4}, {s_app.transcript, sizeof(s_app.transcript)}}, 2, mac));
}

// ---- Pairing ----

PBL_TEST(alo_session, pairing) {
  uint8_t mac[ALO_HASH_LEN];
  uint8_t key[ALO_KEY_LEN];

  prv_pair_to_code();
  pbl_test_assert_eq(s_watch.code, s_app.code);
  pbl_test_assert(s_app.code < 1000000);

  alo_session_answer(&s_watch, true, &s_out);
  (void)prv_reply(ALO_OP_PAIR_CONFIRM, ALO_TAG_LEN);
  prv_app_proof(mac);
  prv_send(ALO_OP_PAIR_FINISH, mac, ALO_TAG_LEN, nullptr, false);
  pbl_test_assert_eq(s_out.event, ALO_SESSION_PAIRED);
  prv_app_hkdf("alo1 key", key);
  pbl_test_assert_mem_eq(s_out.new_key, key, sizeof(key));

  alo_session_key_saved(&s_watch, key, true, &s_out);
  (void)prv_reply(ALO_OP_PAIR_DONE, ALO_TAG_LEN);
  pbl_test_assert_eq(s_watch.step, ALO_PAIR_IDLE);
}

PBL_TEST(alo_session, nothing_without_the_wearer) {
  uint8_t mac[ALO_HASH_LEN];

  prv_pair_to_code();
  // An app that skips the wearer's answer ends the pairing.
  prv_app_proof(mac);
  prv_send(ALO_OP_PAIR_FINISH, mac, ALO_TAG_LEN, nullptr, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_PAIR_ABORT, 1)[0], ALO_PAIR_ABORT_MISMATCH);
  pbl_test_assert_eq(s_out.event, ALO_SESSION_PAIR_ENDED);
  // A late press then does nothing.
  alo_session_answer(&s_watch, true, &s_out);
  pbl_test_assert_eq(s_out.reply_len, 0);
}

PBL_TEST(alo_session, wearer_declines) {
  prv_pair_to_code();
  alo_session_answer(&s_watch, false, &s_out);
  pbl_test_assert_eq(prv_reply(ALO_OP_PAIR_ABORT, 1)[0], ALO_PAIR_ABORT_DECLINED);
  pbl_test_assert_eq(s_watch.step, ALO_PAIR_IDLE);
}

PBL_TEST(alo_session, wrong_proof_from_the_app) {
  uint8_t mac[ALO_HASH_LEN];

  prv_pair_to_code();
  alo_session_answer(&s_watch, true, &s_out);
  prv_app_proof(mac);
  mac[15] ^= 1;
  prv_send(ALO_OP_PAIR_FINISH, mac, ALO_TAG_LEN, nullptr, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_PAIR_ABORT, 1)[0], ALO_PAIR_ABORT_MISMATCH);
}

PBL_TEST(alo_session, code_on_screen_is_not_swapped) {
  prv_pair_to_code();
  const uint32_t code = s_watch.code;
  prv_send(ALO_OP_PAIR_START, s_app.pub, sizeof(s_app.pub), nullptr, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_PAIR_ABORT, 1)[0], ALO_PAIR_ABORT_BUSY);
  pbl_test_assert_eq(s_out.event, ALO_SESSION_NONE);
  pbl_test_assert_eq(s_watch.code, code);
  pbl_test_assert_eq(s_watch.step, ALO_PAIR_WAIT_WEARER);
}

PBL_TEST(alo_session, no_pairing_while_locked_or_paired) {
  pbl_test_assert(alo_crypto_ecdh_keypair(s_app.priv, s_app.pub));
  prv_send(ALO_OP_PAIR_START, s_app.pub, sizeof(s_app.pub), nullptr, true);
  pbl_test_assert_eq(prv_reply(ALO_OP_PAIR_ABORT, 1)[0], ALO_PAIR_ABORT_LOCKED);
  prv_send(ALO_OP_PAIR_START, s_app.pub, sizeof(s_app.pub), s_key, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_PAIR_ABORT, 1)[0], ALO_PAIR_ABORT_ALREADY_PAIRED);
}

PBL_TEST(alo_session, keys_off_the_curve_are_refused) {
  memset(s_app.pub, 0x11, sizeof(s_app.pub));
  prv_send(ALO_OP_PAIR_START, s_app.pub, sizeof(s_app.pub), nullptr, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_PAIR_ABORT, 1)[0], ALO_PAIR_ABORT_FAILED);
  memset(s_app.pub, 0, sizeof(s_app.pub));
  prv_send(ALO_OP_PAIR_START, s_app.pub, sizeof(s_app.pub), nullptr, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_PAIR_ABORT, 1)[0], ALO_PAIR_ABORT_FAILED);
}

PBL_TEST(alo_session, no_randomness_no_pairing) {
  pbl_test_assert(alo_crypto_ecdh_keypair(s_app.priv, s_app.pub));
  s_rng_error = -5;
  prv_send(ALO_OP_PAIR_START, s_app.pub, sizeof(s_app.pub), nullptr, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_PAIR_ABORT, 1)[0], ALO_PAIR_ABORT_FAILED);
}

// ---- Sessions ----

static const uint8_t s_host_proof[] = {0x63, 0x6C, 0x56, 0x03, 0x59, 0x39, 0x40, 0x43,
                                       0xB5, 0x9D, 0xAC, 0x5B, 0xDC, 0x42, 0x55, 0x47};

// Opens the session of the vectors.
static void prv_hello(void) {
  uint8_t nonce[ALO_NONCE_LEN];

  for (size_t i = 0; i < sizeof(nonce); i++) {
    nonce[i] = (uint8_t)(0x10 + i);
  }
  s_counting = true;
  s_next = 0x20;
  prv_send(ALO_OP_AUTH_HELLO, nonce, sizeof(nonce), s_key, false);
}

static void prv_open(void) {
  prv_hello();
  prv_send(ALO_OP_AUTH_PROOF, s_host_proof, sizeof(s_host_proof), s_key, false);
  pbl_test_assert_eq(s_out.event, ALO_SESSION_OPENED);
  pbl_test_assert(s_watch.open);
}

PBL_TEST(alo_session, vectors) {
  static const uint8_t s_watch_proof[] = {0x0F, 0x14, 0x1B, 0xC3, 0x74, 0x61, 0xB7, 0x21,
                                          0x6F, 0x77, 0x42, 0x1B, 0x2B, 0xB6, 0x7B, 0x9D};
  static const uint8_t s_to_watch[] = {0x96, 0x5A, 0x6A, 0xA6, 0x15, 0x00, 0x47, 0x7B,
                                       0xB2, 0x9D, 0xD0, 0xBF, 0xAA, 0x96, 0x87, 0x9E};
  static const uint8_t s_from_watch[] = {0x1B, 0xB1, 0x7F, 0x6A, 0xE4, 0xA4, 0xDF, 0x15,
                                         0xE0, 0x78, 0xFA, 0x34, 0x04, 0xD6, 0x1F, 0x4F};
  uint8_t sealed_lock[] = {0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x40, 0x0A, 0x3A, 0x85, 0x28, 0xDB,
                           0xDA, 0x5C, 0x9B, 0x92, 0x37, 0x38, 0xD1, 0x00, 0x0A, 0xFF, 0xFC};
  size_t len;
  uint32_t counter;

  prv_hello();
  const uint8_t *payload = prv_reply(ALO_OP_AUTH_CHALLENGE, ALO_NONCE_LEN + ALO_TAG_LEN);
  pbl_test_assert_eq(payload[0], 0x20);
  pbl_test_assert_mem_eq(&payload[ALO_NONCE_LEN], s_watch_proof, sizeof(s_watch_proof));
  pbl_test_assert(!s_watch.open);

  prv_send(ALO_OP_AUTH_PROOF, s_host_proof, sizeof(s_host_proof), s_key, false);
  pbl_test_assert_eq(s_out.event, ALO_SESSION_OPENED);
  pbl_test_assert_mem_eq(s_watch.to_watch, s_to_watch, sizeof(s_to_watch));
  pbl_test_assert_mem_eq(s_watch.from_watch, s_from_watch, sizeof(s_from_watch));

  const uint8_t *plain = alo_session_open(&s_watch, ALO_CHANNEL_CONTROL, sealed_lock,
                                          sizeof(sealed_lock), &len, &counter);
  pbl_test_assert(plain != nullptr);
  pbl_test_assert_eq(len, 1);
  pbl_test_assert_eq(plain[0], ALO_OP_LOCK);
  pbl_test_assert_eq(counter, 1);
}

PBL_TEST(alo_session, unpaired_watch_opens_no_session) {
  uint8_t nonce[ALO_NONCE_LEN] = {};

  prv_send(ALO_OP_AUTH_HELLO, nonce, sizeof(nonce), nullptr, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_AUTH_FAIL, 1)[0], ALO_AUTH_FAIL_NOT_PAIRED);
}

PBL_TEST(alo_session, wrong_proof_leaves_the_open_session_alone) {
  uint8_t proof[ALO_TAG_LEN] = {};
  uint8_t keys[ALO_SESSION_KEY_LEN];

  prv_open();
  memcpy(keys, s_watch.to_watch, sizeof(keys));
  prv_hello();
  prv_send(ALO_OP_AUTH_PROOF, proof, sizeof(proof), s_key, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_AUTH_FAIL, 1)[0], ALO_AUTH_FAIL_PROOF);
  pbl_test_assert(s_watch.open);
  pbl_test_assert_mem_eq(s_watch.to_watch, keys, sizeof(keys));
  // A challenge is good for one try.
  prv_send(ALO_OP_AUTH_PROOF, s_host_proof, sizeof(s_host_proof), s_key, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_AUTH_FAIL, 1)[0], ALO_AUTH_FAIL_PROOF);
}

PBL_TEST(alo_session, commands_in_the_clear_are_nothing) {
  prv_open();
  prv_send(ALO_OP_LOCK, nullptr, 0, s_key, false);
  pbl_test_assert_eq(s_out.reply_len, 0);
  pbl_test_assert_eq(s_out.event, ALO_SESSION_NONE);
}

PBL_TEST(alo_session, other_versions_are_told) {
  const uint8_t frame[] = {3, 0, ALO_OP_AUTH_HELLO};

  alo_session_handle_clear(&s_watch, frame, sizeof(frame), s_key, false, &s_out);
  pbl_test_assert_eq(prv_reply(ALO_OP_AUTH_FAIL, 1)[0], ALO_AUTH_FAIL_VERSION);
}

// Seals as the app would.
static size_t prv_seal(uint8_t *frame, enum alo_channel channel, uint32_t counter,
                       const char *text) {
  uint8_t nonce[ALO_GCM_NONCE_LEN];
  const size_t len = strlen(text);
  uint8_t *data = &frame[ALO_SEALED_HEADER_LEN];

  alo_wire_put_sealed_header(frame, s_watch.version, counter);
  alo_wire_nonce(nonce, ALO_DIR_TO_WATCH, channel, counter);
  memcpy(data, text, len);
  pbl_test_assert(alo_crypto_seal(s_watch.to_watch, nonce, frame, ALO_SEALED_HEADER_LEN, data, len,
                                  &data[len]));
  return ALO_SEALED_OVERHEAD + len;
}

PBL_TEST(alo_session, replays_and_forgeries) {
  uint8_t frame[64];
  uint8_t copy[64];
  size_t len;
  uint32_t counter;

  prv_open();
  const size_t frame_len = prv_seal(frame, ALO_CHANNEL_CONTROL, 5, "hello");
  // Each bit counts: the header, the data and the tag.
  for (size_t i = 0; i < frame_len; i++) {
    memcpy(copy, frame, frame_len);
    copy[i] ^= 0x80;
    pbl_test_assert(alo_session_open(&s_watch, ALO_CHANNEL_CONTROL, copy, frame_len, &len,
                                     &counter) == nullptr);
  }
  // Nor is it one for another characteristic.
  memcpy(copy, frame, frame_len);
  pbl_test_assert(alo_session_open(&s_watch, ALO_CHANNEL_ENSO, copy, frame_len, &len, &counter) ==
                  nullptr);
  // Forgeries did not use its counter up.
  memcpy(copy, frame, frame_len);
  pbl_test_assert(
      alo_session_open(&s_watch, ALO_CHANNEL_CONTROL, copy, frame_len, &len, &counter) != nullptr);
  memcpy(copy, frame, frame_len);
  pbl_test_assert(
      alo_session_open(&s_watch, ALO_CHANNEL_CONTROL, copy, frame_len, &len, &counter) == nullptr);
  const size_t older_len = prv_seal(copy, ALO_CHANNEL_CONTROL, 4, "older");
  pbl_test_assert(
      alo_session_open(&s_watch, ALO_CHANNEL_CONTROL, copy, older_len, &len, &counter) == nullptr);
}

PBL_TEST(alo_session, seal_counts_each_channel) {
  uint8_t a[64];
  uint8_t b[64];

  pbl_test_assert_eq(alo_session_seal(&s_watch, ALO_CHANNEL_AUDIO, a, 4), 0);
  prv_open();
  memcpy(&a[ALO_SEALED_HEADER_LEN], "same", 4);
  memcpy(&b[ALO_SEALED_HEADER_LEN], "same", 4);
  pbl_test_assert_eq(alo_session_seal(&s_watch, ALO_CHANNEL_AUDIO, a, 4), ALO_SEALED_OVERHEAD + 4);
  pbl_test_assert_eq(alo_session_seal(&s_watch, ALO_CHANNEL_CONTROL, b, 4),
                     ALO_SEALED_OVERHEAD + 4);
  pbl_test_assert_eq(alo_get_u32(&a[2]), 1);
  pbl_test_assert_eq(alo_get_u32(&b[2]), 1);
  pbl_test_assert(memcmp(&a[ALO_SEALED_HEADER_LEN], &b[ALO_SEALED_HEADER_LEN], 4) != 0);
  pbl_test_assert_eq(alo_session_seal(&s_watch, ALO_CHANNEL_AUDIO, a, ALO_PLAIN_MAX + 1), 0);

  // Rather than use a nonce twice, the session ends.
  s_watch.tx_counter[ALO_CHANNEL_AUDIO] = UINT32_MAX;
  pbl_test_assert_eq(alo_session_seal(&s_watch, ALO_CHANNEL_AUDIO, a, 4), 0);
  pbl_test_assert(!s_watch.open);
}

PBL_TEST(alo_session, reset_leaves_no_keys) {
  static const uint8_t s_zeros[ALO_KEY_LEN];

  prv_pair_to_code();
  prv_open();
  alo_session_reset(&s_watch);
  pbl_test_assert(!s_watch.open);
  pbl_test_assert_mem_eq(s_watch.to_watch, s_zeros, sizeof(s_watch.to_watch));
  pbl_test_assert_mem_eq(s_watch.from_watch, s_zeros, sizeof(s_watch.from_watch));
  pbl_test_assert_mem_eq(s_watch.shared, s_zeros, sizeof(s_watch.shared));
  pbl_test_assert_mem_eq(s_watch.priv, s_zeros, sizeof(s_watch.priv));
}

// ---- Version 2 ----

// From the Python client too, with 03 03... as the app's private key.
static const uint8_t s_app_pub_v2[] = {0x5D, 0xFE, 0xDD, 0x3B, 0x6B, 0xD4, 0x7F, 0x6F,
                                       0xA2, 0x8E, 0xE1, 0x5D, 0x96, 0x9D, 0x5B, 0xB0,
                                       0xEA, 0x53, 0x77, 0x4D, 0x48, 0x8B, 0xDA, 0xF9,
                                       0xDF, 0x1C, 0x6E, 0x01, 0x24, 0xB3, 0xEF, 0x22};
static const uint8_t s_host_proof_v2[] = {0x87, 0xD4, 0x33, 0x37, 0x49, 0xE0, 0xEF, 0x8D,
                                          0x11, 0xA9, 0xE7, 0x80, 0x8C, 0xCA, 0x48, 0x90};

static void prv_hello_v2(const uint8_t pub[ALO_X25519_LEN]) {
  uint8_t hello[ALO_NONCE_LEN + ALO_X25519_LEN];

  for (size_t i = 0; i < ALO_NONCE_LEN; i++) {
    hello[i] = (uint8_t)(0x10 + i);
  }
  memcpy(&hello[ALO_NONCE_LEN], pub, ALO_X25519_LEN);
  // The nonce of the watch is 20..2F and its private key 30..4F. What follows only blinds.
  s_counting = true;
  s_next = 0x20;
  prv_send_version(ALO_PROTO_V2, ALO_OP_AUTH_HELLO, hello, sizeof(hello), s_key, false);
}

static void prv_open_v2(void) {
  prv_hello_v2(s_app_pub_v2);
  prv_send_version(ALO_PROTO_V2, ALO_OP_AUTH_PROOF, s_host_proof_v2, sizeof(s_host_proof_v2), s_key,
                   false);
  pbl_test_assert_eq(s_out.event, ALO_SESSION_OPENED);
  pbl_test_assert(alo_session_is_v2(&s_watch));
}

PBL_TEST(alo_session, v2_vectors) {
  static const uint8_t s_watch_pub[] = {0x34, 0xE4, 0x2D, 0x4A, 0xF5, 0xEF, 0x94, 0xA0,
                                        0x7A, 0x3A, 0x84, 0x20, 0x1B, 0x88, 0x9D, 0x4C,
                                        0xD1, 0xA7, 0x43, 0xCB, 0x27, 0xB1, 0x1B, 0x6A,
                                        0x10, 0x43, 0x8A, 0x8F, 0xEB, 0x8E, 0x58, 0x47};
  static const uint8_t s_watch_proof[] = {0x8D, 0x46, 0xDA, 0x56, 0x11, 0xD7, 0x8C, 0x1D,
                                          0xBB, 0xEB, 0x7C, 0x02, 0xEE, 0xAA, 0xC6, 0xF4};
  static const uint8_t s_to_watch[] = {0x78, 0x66, 0x26, 0x63, 0x87, 0x15, 0xC4, 0x0A,
                                       0xD5, 0x6B, 0xD2, 0x50, 0x48, 0x8B, 0x55, 0xC4};
  static const uint8_t s_from_watch[] = {0xA9, 0xB5, 0xDD, 0x8B, 0x1F, 0xA9, 0x50, 0xBD,
                                         0xB0, 0xF9, 0x11, 0x52, 0x07, 0x25, 0x8D, 0xA4};
  uint8_t sealed_lock[] = {0x02, 0x01, 0x01, 0x00, 0x00, 0x00, 0x08, 0x58, 0x54, 0x5F, 0xA4, 0x84,
                           0xB7, 0x7F, 0xF4, 0x0D, 0x28, 0x2C, 0x4F, 0x74, 0x1B, 0x73, 0x17};
  size_t len;
  uint32_t counter;

  prv_hello_v2(s_app_pub_v2);
  const uint8_t *payload = prv_reply_version(ALO_PROTO_V2, ALO_OP_AUTH_CHALLENGE,
                                             ALO_NONCE_LEN + ALO_X25519_LEN + ALO_TAG_LEN);
  pbl_test_assert_eq(payload[0], 0x20);
  pbl_test_assert_mem_eq(&payload[ALO_NONCE_LEN], s_watch_pub, sizeof(s_watch_pub));
  pbl_test_assert_mem_eq(&payload[ALO_NONCE_LEN + ALO_X25519_LEN], s_watch_proof,
                         sizeof(s_watch_proof));
  prv_send_version(ALO_PROTO_V2, ALO_OP_AUTH_PROOF, s_host_proof_v2, sizeof(s_host_proof_v2), s_key,
                   false);
  pbl_test_assert_eq(s_out.event, ALO_SESSION_OPENED);
  pbl_test_assert_mem_eq(s_watch.to_watch, s_to_watch, sizeof(s_to_watch));
  pbl_test_assert_mem_eq(s_watch.from_watch, s_from_watch, sizeof(s_from_watch));

  const uint8_t *plain = alo_session_open(&s_watch, ALO_CHANNEL_CONTROL, sealed_lock,
                                          sizeof(sealed_lock), &len, &counter);
  pbl_test_assert(plain != nullptr);
  pbl_test_assert_eq(plain[0], ALO_OP_LOCK);
}

PBL_TEST(alo_session, v2_keys_are_new_each_time) {
  uint8_t before[ALO_SESSION_KEY_LEN];
  uint8_t pub[ALO_X25519_LEN];

  prv_hello_v2(s_app_pub_v2);
  memcpy(before, s_watch.next_to_watch, sizeof(before));
  memcpy(pub, &s_out.reply[ALO_CLEAR_HEADER_LEN + ALO_NONCE_LEN], sizeof(pub));
  // The same watch key and the same hello, but the watch made another key pair.
  s_counting = false;
  uint8_t hello[ALO_NONCE_LEN + ALO_X25519_LEN] = {};
  memcpy(&hello[ALO_NONCE_LEN], s_app_pub_v2, ALO_X25519_LEN);
  prv_send_version(ALO_PROTO_V2, ALO_OP_AUTH_HELLO, hello, sizeof(hello), s_key, false);
  pbl_test_assert(memcmp(before, s_watch.next_to_watch, sizeof(before)) != 0);
  pbl_test_assert(memcmp(pub, &s_out.reply[ALO_CLEAR_HEADER_LEN + ALO_NONCE_LEN], sizeof(pub)) !=
                  0);
}

PBL_TEST(alo_session, v2_needs_the_watch_key) {
  uint8_t other[ALO_KEY_LEN] = {1};
  uint8_t hello[ALO_NONCE_LEN + ALO_X25519_LEN] = {};

  memcpy(&hello[ALO_NONCE_LEN], s_app_pub_v2, ALO_X25519_LEN);
  s_counting = true;
  s_next = 0x20;
  prv_send_version(ALO_PROTO_V2, ALO_OP_AUTH_HELLO, hello, sizeof(hello), other, false);
  prv_send_version(ALO_PROTO_V2, ALO_OP_AUTH_PROOF, s_host_proof_v2, sizeof(s_host_proof_v2), other,
                   false);
  pbl_test_assert_eq(prv_reply_version(ALO_PROTO_V2, ALO_OP_AUTH_FAIL, 1)[0], ALO_AUTH_FAIL_PROOF);
  pbl_test_assert(!s_watch.open);
  prv_send_version(ALO_PROTO_V2, ALO_OP_AUTH_HELLO, hello, sizeof(hello), nullptr, false);
  pbl_test_assert_eq(prv_reply_version(ALO_PROTO_V2, ALO_OP_AUTH_FAIL, 1)[0],
                     ALO_AUTH_FAIL_NOT_PAIRED);
}

PBL_TEST(alo_session, v2_refuses_keys_everybody_knows) {
  // Points of small order: 0, 1 and p - 1, which lead to a secret of zeros.
  static const uint8_t s_weak[][ALO_X25519_LEN] = {
    {0},
    {1},
    {0xEC, [1 ... 30] = 0xFF, [31] = 0x7F},
  };
  uint8_t hello[ALO_NONCE_LEN + ALO_X25519_LEN] = {};

  for (size_t i = 0; i < PBL_ARRAY_SIZE(s_weak); i++) {
    memcpy(&hello[ALO_NONCE_LEN], s_weak[i], ALO_X25519_LEN);
    prv_send_version(ALO_PROTO_V2, ALO_OP_AUTH_HELLO, hello, sizeof(hello), s_key, false);
    pbl_test_assert_eq(prv_reply_version(ALO_PROTO_V2, ALO_OP_AUTH_FAIL, 1)[0],
                       ALO_AUTH_FAIL_PROOF);
    pbl_test_assert_eq(s_watch.challenged, 0);
  }
}

PBL_TEST(alo_session, versions_do_not_mix) {
  uint8_t frame[64];
  size_t len;
  uint32_t counter;

  // A proof in the other version answers no challenge.
  prv_hello_v2(s_app_pub_v2);
  prv_send(ALO_OP_AUTH_PROOF, s_host_proof_v2, sizeof(s_host_proof_v2), s_key, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_AUTH_FAIL, 1)[0], ALO_AUTH_FAIL_PROOF);
  prv_hello();
  prv_send_version(ALO_PROTO_V2, ALO_OP_AUTH_PROOF, s_host_proof, sizeof(s_host_proof), s_key,
                   false);
  pbl_test_assert_eq(prv_reply_version(ALO_PROTO_V2, ALO_OP_AUTH_FAIL, 1)[0], ALO_AUTH_FAIL_PROOF);
  // Nor does a hello of the wrong size for its version.
  prv_send(ALO_OP_AUTH_HELLO, s_app_pub_v2, sizeof(s_app_pub_v2), s_key, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_AUTH_FAIL, 1)[0], ALO_AUTH_FAIL_PROOF);

  // Version 1 still opens a session of version 1, whose frames carry a 1.
  prv_open();
  pbl_test_assert_eq(s_watch.version, ALO_PROTO_V1);
  pbl_test_assert(!alo_session_is_v2(&s_watch));
  const size_t frame_len = prv_seal(frame, ALO_CHANNEL_CONTROL, 1, "x");
  pbl_test_assert_eq(frame[0], ALO_PROTO_V1);
  frame[0] = ALO_PROTO_V2;
  pbl_test_assert(
      alo_session_open(&s_watch, ALO_CHANNEL_CONTROL, frame, frame_len, &len, &counter) == nullptr);

  prv_open_v2();
  (void)alo_session_seal(&s_watch, ALO_CHANNEL_CONTROL, frame, 1);
  pbl_test_assert_eq(frame[0], ALO_PROTO_V2);
}

PBL_TEST(alo_session, v2_pairing_is_version_1) {
  prv_send_version(ALO_PROTO_V2, ALO_OP_PAIR_START, s_app.pub, sizeof(s_app.pub), nullptr, false);
  pbl_test_assert_eq(prv_reply(ALO_OP_PAIR_ABORT, 1)[0], ALO_PAIR_ABORT_VERSION);
}

PBL_TEST(alo_session, strangers_cannot_keep_the_watch_busy) {
  for (int i = 0; i < 8; i++) {
    prv_hello_v2(s_app_pub_v2);
    (void)prv_reply_version(ALO_PROTO_V2, ALO_OP_AUTH_CHALLENGE,
                            ALO_NONCE_LEN + ALO_X25519_LEN + ALO_TAG_LEN);
  }
  prv_hello_v2(s_app_pub_v2);
  pbl_test_assert_eq(prv_reply_version(ALO_PROTO_V2, ALO_OP_AUTH_FAIL, 1)[0], ALO_AUTH_FAIL_WAIT);
  // Until the link is lost.
  alo_session_reset(&s_watch);
  prv_open_v2();
  pbl_test_assert_eq(s_watch.hellos, 0);
}

PBL_TEST(alo_session, v2_leaves_no_keys) {
  static const uint8_t s_zeros[ALO_KEY_LEN];

  prv_hello_v2(s_app_pub_v2);
  s_rng_error = -5;
  prv_hello_v2(s_app_pub_v2);
  pbl_test_assert_eq(prv_reply_version(ALO_PROTO_V2, ALO_OP_AUTH_FAIL, 1)[0], ALO_AUTH_FAIL_PROOF);
  pbl_test_assert_mem_eq(s_watch.next_to_watch, s_zeros, sizeof(s_watch.next_to_watch));
  pbl_test_assert_mem_eq(s_watch.next_proof, s_zeros, sizeof(s_watch.next_proof));
}

// ---- Primitives ----

PBL_TEST(alo_session, x25519) {
  // RFC 7748, section 5.2, the first vector.
  static const uint8_t s_scalar[] = {0xA5, 0x46, 0xE3, 0x6B, 0xF0, 0x52, 0x7C, 0x9D,
                                     0x3B, 0x16, 0x15, 0x4B, 0x82, 0x46, 0x5E, 0xDD,
                                     0x62, 0x14, 0x4C, 0x0A, 0xC1, 0xFC, 0x5A, 0x18,
                                     0x50, 0x6A, 0x22, 0x44, 0xBA, 0x44, 0x9A, 0xC4};
  static const uint8_t s_point[] = {0xE6, 0xDB, 0x68, 0x67, 0x58, 0x30, 0x30, 0xDB,
                                    0x35, 0x94, 0xC1, 0xA4, 0x24, 0xB1, 0x5F, 0x7C,
                                    0x72, 0x66, 0x24, 0xEC, 0x26, 0xB3, 0x35, 0x3B,
                                    0x10, 0xA9, 0x03, 0xA6, 0xD0, 0xAB, 0x1C, 0x4C};
  static const uint8_t s_product[] = {0xC3, 0xDA, 0x55, 0x37, 0x9D, 0xE9, 0xC6, 0x90,
                                      0x8E, 0x94, 0xEA, 0x4D, 0xF2, 0x8D, 0x08, 0x4F,
                                      0x32, 0xEC, 0xCF, 0x03, 0x49, 0x1C, 0x71, 0xF7,
                                      0x54, 0xB4, 0x07, 0x55, 0x77, 0xA2, 0x85, 0x52};
  uint8_t out[ALO_X25519_LEN];

  pbl_test_assert(alo_crypto_x25519_shared(s_scalar, s_point, out));
  pbl_test_assert_mem_eq(out, s_product, sizeof(out));
}

PBL_TEST(alo_session, hmac_long_keys) {
  // RFC 4231, test case 6.
  static const uint8_t s_expected[] = {0x60, 0xE4, 0x31, 0x59, 0x1E, 0xE0, 0xB6, 0x7F,
                                       0x0D, 0x8A, 0x26, 0xAA, 0xCB, 0xF5, 0xB7, 0x7F};
  static const char s_text[] = "Test Using Larger Than Block-Size Key - Hash Key First";
  uint8_t key[131];
  uint8_t mac[ALO_HASH_LEN];

  memset(key, 0xAA, sizeof(key));
  pbl_test_assert(
      alo_crypto_hmac(key, sizeof(key), &(struct alo_bytes){s_text, sizeof(s_text) - 1}, 1, mac));
  pbl_test_assert_mem_eq(mac, s_expected, sizeof(s_expected));
}
