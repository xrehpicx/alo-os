/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <pbl_test.h>
#include <services/alo/alo_context.h>
#include <services/alo/alo_crypto.h>

void alo_crypto_wipe(void *buf, size_t len) {
  memset(buf, 0, len);
}

static struct alo_context s_ring;
static const struct alo_context_gate s_open = {
  .session_v2 = true, .phone_state = ALO_PHONE_AMBIENT
};
static uint8_t s_out[ALO_CONTEXT_LEN];

PBL_TEST_SETUP(alo_context) {
  memset(&s_ring, 0, sizeof(s_ring));
}

PBL_TEST_TEARDOWN(alo_context) {
}

static bool prv_add(const struct alo_context_gate *gate, uint8_t value) {
  const uint8_t tlv[] = {ALO_CONTEXT_BODY, 1, value};
  return alo_context_add(&s_ring, gate, 0x1122334455667788ULL, tlv, sizeof(tlv));
}

// Nothing of it is left, not even in memory that is not in use.
static void prv_assert_wiped(void) {
  static const struct alo_context s_empty;
  pbl_test_assert_mem_eq(&s_ring, &s_empty, sizeof(s_ring));
}

PBL_TEST(alo_context, in_order) {
  static const uint8_t s_expected[] = {
    0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, ALO_CONTEXT_BODY, 1, 2
  };

  pbl_test_assert_eq(alo_context_peek(&s_ring, &s_open, s_out), 0);
  pbl_test_assert(prv_add(&s_open, 2));
  pbl_test_assert(prv_add(&s_open, 3));
  pbl_test_assert_eq(alo_context_peek(&s_ring, &s_open, s_out), sizeof(s_expected));
  pbl_test_assert_mem_eq(s_out, s_expected, sizeof(s_expected));
  alo_context_pop(&s_ring);
  (void)alo_context_peek(&s_ring, &s_open, s_out);
  pbl_test_assert_eq(s_out[10], 3);
  alo_context_pop(&s_ring);
  pbl_test_assert_eq(alo_context_peek(&s_ring, &s_open, s_out), 0);
  alo_context_pop(&s_ring);
}

PBL_TEST(alo_context, the_oldest_goes) {
  for (uint8_t i = 0; i < ALO_CONTEXT_SLOTS + 2; i++) {
    pbl_test_assert(prv_add(&s_open, i));
  }
  for (uint8_t i = 2; i < ALO_CONTEXT_SLOTS + 2; i++) {
    pbl_test_assert(alo_context_peek(&s_ring, &s_open, s_out) > 0);
    pbl_test_assert_eq(s_out[10], i);
    alo_context_pop(&s_ring);
  }
}

PBL_TEST(alo_context, dropped_and_never_made_up_for) {
  const struct alo_context_gate shut[] = {
    {.session_v2 = true, .phone_state = ALO_PHONE_AMBIENT, .locked = true},
    {.session_v2 = true, .phone_state = ALO_PHONE_AMBIENT, .ghost = true},
    {.session_v2 = true, .phone_state = ALO_PHONE_AMBIENT | ALO_PHONE_PAUSED},
    {.session_v2 = true, .phone_state = ALO_PHONE_MEETING},
    {.session_v2 = false, .phone_state = ALO_PHONE_AMBIENT},
    {},
  };

  for (size_t i = 0; i < sizeof(shut) / sizeof(shut[0]); i++) {
    // Kept while it was allowed, gone when it is to be sent.
    pbl_test_assert(prv_add(&s_open, 1));
    pbl_test_assert_eq(alo_context_peek(&s_ring, &shut[i], s_out), 0);
    prv_assert_wiped();
    // Not kept at all, and what was there goes too.
    pbl_test_assert(prv_add(&s_open, 1));
    pbl_test_assert(!prv_add(&shut[i], 2));
    prv_assert_wiped();
    // Nothing shows up once it is allowed again.
    pbl_test_assert_eq(alo_context_peek(&s_ring, &s_open, s_out), 0);
  }
}

PBL_TEST(alo_context, a_whole_song_fits) {
  char text[ALO_CONTEXT_TEXT_MAX];
  uint8_t tlv[ALO_CONTEXT_TLV_MAX];
  size_t len = 0;

  memset(text, 'x', sizeof(text));
  len = alo_wire_put_tlv(tlv, sizeof(tlv), len, ALO_CONTEXT_TITLE, text, sizeof(text));
  len = alo_wire_put_tlv(tlv, sizeof(tlv), len, ALO_CONTEXT_ARTIST, text, sizeof(text));
  len = alo_wire_put_tlv(tlv, sizeof(tlv), len, ALO_CONTEXT_ALBUM, text, sizeof(text));
  len = alo_wire_put_tlv(tlv, sizeof(tlv), len, ALO_CONTEXT_PLAYING, &(uint8_t){1}, 1);
  pbl_test_assert_eq(len, ALO_CONTEXT_TLV_MAX);
  pbl_test_assert(alo_context_add(&s_ring, &s_open, 1, tlv, len));
  pbl_test_assert_eq(alo_context_peek(&s_ring, &s_open, s_out), ALO_CONTEXT_LEN);
  static_assert(1 + ALO_CONTEXT_LEN <= ALO_PLAIN_MAX);
}
