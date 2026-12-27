/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <pbl_test.h>
#include <services/alo/alo_burst.h>

static struct alo_burst s_burst;
static uint8_t s_packet[ALO_PLAIN_MAX];

PBL_TEST_SETUP(alo_burst) {
  alo_burst_begin(&s_burst);
}

PBL_TEST_TEARDOWN(alo_burst) {
}

// Each frame says its number, for the tests to compare with what the packet says.
static void prv_put(size_t len) {
  uint8_t frame[ALO_BURST_MAX_LEN];

  memset(frame, (uint8_t)s_burst.next_seq, sizeof(frame));
  alo_burst_put(&s_burst, frame, len);
}

// Checks every frame of the next packet. @return The number after its last, 0 without a packet.
static uint32_t prv_take(uint32_t *first) {
  const size_t len = alo_burst_take(&s_burst, 7, s_packet, sizeof(s_packet));

  if (len == 0) {
    return 0;
  }
  pbl_test_assert(len <= sizeof(s_packet));
  pbl_test_assert_eq(alo_get_u16(s_packet), 7);
  uint32_t seq = alo_get_u32(&s_packet[2]);
  *first = seq;
  size_t i = ALO_AUDIO_HEADER_LEN;
  for (uint8_t n = 0; n < s_packet[6]; n++) {
    pbl_test_assert_eq(s_packet[i + 1], (uint8_t)seq);
    i += 1U + s_packet[i];
    seq++;
  }
  pbl_test_assert_eq(i, len);
  return seq;
}

PBL_TEST(alo_burst, all_of_it_in_order) {
  uint32_t expected = 0;
  uint32_t first;

  for (int i = 0; i < 100; i++) {
    prv_put(25);
  }
  for (uint32_t next = prv_take(&first); next != 0; next = prv_take(&first)) {
    pbl_test_assert_eq(first, expected);
    expected = next;
  }
  pbl_test_assert_eq(expected, 100);
  pbl_test_assert_eq(s_burst.used, 0);
}

PBL_TEST(alo_burst, long_frames_make_short_packets) {
  uint32_t first;

  for (int i = 0; i < 4; i++) {
    prv_put(ALO_BURST_MAX_LEN);
  }
  pbl_test_assert_eq(prv_take(&first), 3);
  pbl_test_assert_eq(prv_take(&first), 4);
}

PBL_TEST(alo_burst, a_full_buffer_leaves_a_gap_that_shows) {
  uint32_t expected = 0;
  uint32_t first;
  uint32_t next;

  // The radio is stuck for a minute.
  for (int i = 0; i < 3000; i++) {
    prv_put(25);
  }
  const uint32_t kept = ALO_BURST_SIZE / 26;
  // It sends a little, and there is room again. What comes now must not pass for what was lost.
  next = prv_take(&first);
  pbl_test_assert_eq(first, 0);
  prv_put(25);
  while (next != 0) {
    pbl_test_assert_eq(first, expected);
    expected = next;
    next = prv_take(&first);
  }
  pbl_test_assert_eq(expected, kept);
  // The next one has its true number.
  prv_put(25);
  pbl_test_assert_eq(prv_take(&first), 3002);
  pbl_test_assert_eq(first, 3001);
}

PBL_TEST(alo_burst, a_frame_that_failed_is_a_gap_too) {
  uint32_t first;

  prv_put(25);
  prv_put(0);
  prv_put(25);
  pbl_test_assert_eq(prv_take(&first), 1);
  pbl_test_assert_eq(prv_take(&first), 0);
  prv_put(25);
  pbl_test_assert_eq(prv_take(&first), 4);
  pbl_test_assert_eq(first, 3);
}
