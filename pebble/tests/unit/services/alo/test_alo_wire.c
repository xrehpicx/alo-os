/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <pbl_test.h>
#include <pebble/services/alo/alo_wire.h>

PBL_TEST(alo_wire, clear_frame) {
  static const uint8_t s_expected[] = {0x01, 0x00, 0x10, 0xAA, 0xBB};
  static const uint8_t s_payload[] = {0xAA, 0xBB};
  uint8_t frame[8];
  uint8_t opcode;
  const uint8_t *payload;
  size_t len;

  pbl_test_assert_eq(alo_wire_put_clear(frame, sizeof(frame), ALO_OP_AUTH_HELLO, s_payload, 2), 5);
  pbl_test_assert_mem_eq(frame, s_expected, sizeof(s_expected));
  pbl_test_assert(alo_wire_get_clear(frame, 5, &opcode, &payload, &len));
  pbl_test_assert_eq(opcode, ALO_OP_AUTH_HELLO);
  pbl_test_assert_eq(len, 2);

  // Does not fit, cut short, of another version, sealed.
  pbl_test_assert_eq(alo_wire_put_clear(frame, 4, ALO_OP_AUTH_HELLO, s_payload, 2), 0);
  pbl_test_assert(!alo_wire_get_clear(frame, 2, &opcode, &payload, &len));
  frame[0] = 2;
  pbl_test_assert(!alo_wire_get_clear(frame, 5, &opcode, &payload, &len));
  frame[0] = 1;
  frame[1] = ALO_FRAME_SEALED;
  pbl_test_assert(!alo_wire_get_clear(frame, 5, &opcode, &payload, &len));
}

PBL_TEST(alo_wire, sealed_header) {
  static const uint8_t s_expected[] = {0x01, 0x01, 0x78, 0x56, 0x34, 0x12};
  uint8_t frame[ALO_FRAME_MAX + 1] = {};
  uint32_t counter = 0;

  alo_wire_put_sealed_header(frame, 0x12345678);
  pbl_test_assert_mem_eq(frame, s_expected, sizeof(s_expected));
  pbl_test_assert(alo_wire_get_sealed_header(frame, ALO_SEALED_OVERHEAD + 1, &counter));
  pbl_test_assert_eq(counter, 0x12345678);
  // An opcode at least, a notification at most.
  pbl_test_assert(!alo_wire_get_sealed_header(frame, ALO_SEALED_OVERHEAD, &counter));
  pbl_test_assert(alo_wire_get_sealed_header(frame, ALO_FRAME_MAX, &counter));
  pbl_test_assert(!alo_wire_get_sealed_header(frame, ALO_FRAME_MAX + 1, &counter));
}

PBL_TEST(alo_wire, nonces_differ_by_direction_and_channel) {
  uint8_t a[ALO_GCM_NONCE_LEN];
  uint8_t b[ALO_GCM_NONCE_LEN];
  static const uint8_t s_expected[] = {0x01, 0x03, 0, 0, 0, 0, 0, 0, 0x05, 0, 0, 0};

  alo_wire_nonce(a, ALO_DIR_TO_WATCH, ALO_CHANNEL_ENSO, 5);
  pbl_test_assert_mem_eq(a, s_expected, sizeof(a));
  alo_wire_nonce(b, ALO_DIR_FROM_WATCH, ALO_CHANNEL_ENSO, 5);
  pbl_test_assert(memcmp(a, b, sizeof(a)) != 0);
  alo_wire_nonce(b, ALO_DIR_TO_WATCH, ALO_CHANNEL_CONTROL, 5);
  pbl_test_assert(memcmp(a, b, sizeof(a)) != 0);
}

PBL_TEST(alo_wire, status) {
  const struct alo_status status = {
    .flags = ALO_STATUS_LOCKED | ALO_STATUS_QUIET,
    .battery_percent = 80,
    .pending_events = 2,
    .lock_epoch = 7,
    .stream_id = 0x0102,
    .utc_ms = 0x0000019B0A0B0C0DULL,
    .mono_ms = 9,
  };
  static const uint8_t s_expected[ALO_STATUS_LEN] = {
    0x11, 0x00, 80,   2, 7, 0, 0, 0, 0x02, 0x01, 0x0D, 0x0C, 0x0B,
    0x0A, 0x9B, 0x01, 0, 0, 9, 0, 0, 0,    0,    0,    0,    0,
  };
  uint8_t out[ALO_STATUS_LEN];

  pbl_test_assert_eq(alo_wire_put_status(out, &status), ALO_STATUS_LEN);
  pbl_test_assert_mem_eq(out, s_expected, sizeof(out));
}

PBL_TEST(alo_wire, record_state) {
  const struct alo_record_state state = {
    .stream_id = 3,
    .recording = true,
    .sample_rate = 16000,
    .frame_samples = 320,
    .speex_bitstream = 4,
    .utc_ms = 1,
    .mono_ms = 2,
  };
  static const uint8_t s_expected[ALO_RECORD_STATE_LEN] = {
    3, 0, 1, 0, 1, 4, 0x80, 0x3E, 0x40, 0x01, 1, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0,
  };
  uint8_t out[ALO_RECORD_STATE_LEN];

  pbl_test_assert_eq(alo_wire_put_record_state(out, &state), ALO_RECORD_STATE_LEN);
  pbl_test_assert_mem_eq(out, s_expected, sizeof(out));
}

PBL_TEST(alo_wire, events) {
  struct alo_event event = {
    .opcode = ALO_OP_MARK,
    .source = ALO_SOURCE_TOUCH,
    .flags = ALO_EVENT_LATE,
    .stream_id = 5,
    .window_s = 60,
    .id = 9,
    .audio_seq = 300,
  };
  uint8_t out[ALO_EVENT_MAX_LEN];

  pbl_test_assert_eq(alo_wire_put_event(out, &event), 28);
  pbl_test_assert_eq(alo_get_u32(out), 9);
  pbl_test_assert_eq(out[20], ALO_SOURCE_TOUCH);
  pbl_test_assert_eq(out[21], ALO_EVENT_LATE);
  pbl_test_assert_eq(alo_get_u16(&out[22]), 5);
  pbl_test_assert_eq(alo_get_u32(&out[24]), 300);
  event.opcode = ALO_OP_STRIKE_THAT;
  pbl_test_assert_eq(alo_wire_put_event(out, &event), 24);
  pbl_test_assert_eq(alo_get_u16(&out[22]), 60);
  event.opcode = ALO_OP_THE_ASK_STOP;
  pbl_test_assert_eq(alo_wire_put_event(out, &event), 22);
  event.opcode = ALO_OP_LOCK;
  pbl_test_assert_eq(alo_wire_put_event(out, &event), 0);
}

PBL_TEST(alo_wire, info) {
  struct alo_info info = {
    .board = ALO_BOARD_GABBRO,
    .hw_platform = 21,
    .features = ALO_FEATURE_TOUCH | ALO_FEATURE_ROUND,
    .state = ALO_INFO_CAN_PAIR,
    .os_version = {0, 1, 0},
  };
  uint8_t out[ALO_INFO_LEN];

  // The longest tag stays terminated.
  memset(info.fw_version, 'x', sizeof(info.fw_version));
  pbl_test_assert_eq(alo_wire_put_info(out, &info), ALO_INFO_LEN);
  pbl_test_assert_eq(out[0], ALO_PROTO_VERSION);
  pbl_test_assert_eq(out[1], ALO_BOARD_GABBRO);
  pbl_test_assert_eq(out[2], 21);
  pbl_test_assert_eq(out[3], ALO_INFO_CAN_PAIR);
  pbl_test_assert_eq(alo_get_u32(&out[4]), 0x21);
  pbl_test_assert_eq(out[9], 1);
  pbl_test_assert_eq(out[42], 'x');
  pbl_test_assert_eq(out[43], 0);
}

PBL_TEST(alo_wire, haptic) {
  static const uint8_t s_buzz[] = {0, 3, 80, 0, 60, 0, 0xE8, 0x03};
  static const uint8_t s_none[] = {0, 0};
  static const uint8_t s_zero[] = {0, 1, 0, 0};
  static const uint8_t s_long[] = {0, 1, 0xE9, 0x03};
  static const uint8_t s_flags[] = {1, 1, 80, 0};
  uint8_t many[2 + (2 * ALO_HAPTIC_MAX_SEGMENTS)] = {0, 6};
  struct alo_haptic haptic;

  pbl_test_assert(alo_wire_get_haptic(s_buzz, sizeof(s_buzz), &haptic));
  pbl_test_assert_eq(haptic.count, 3);
  pbl_test_assert_eq(haptic.segments_ms[2], 1000);
  pbl_test_assert(!alo_wire_get_haptic(s_buzz, sizeof(s_buzz) - 1, &haptic));
  pbl_test_assert(!alo_wire_get_haptic(s_none, sizeof(s_none), &haptic));
  pbl_test_assert(!alo_wire_get_haptic(s_zero, sizeof(s_zero), &haptic));
  pbl_test_assert(!alo_wire_get_haptic(s_long, sizeof(s_long), &haptic));
  pbl_test_assert(!alo_wire_get_haptic(s_flags, sizeof(s_flags), &haptic));
  pbl_test_assert(!alo_wire_get_haptic(s_buzz, 1, &haptic));

  // Six seconds in all is too much of one.
  for (int i = 0; i < 6; i++) {
    many[2 + (2 * i)] = 0xE8;
    many[3 + (2 * i)] = 0x03;
  }
  pbl_test_assert(!alo_wire_get_haptic(many, 14, &haptic));
  many[1] = 5;
  pbl_test_assert(alo_wire_get_haptic(many, 12, &haptic));
}

static void prv_enso(uint8_t data[ALO_ENSO_LEN]) {
  memset(data, 0, ALO_ENSO_LEN);
  data[0] = ALO_ENSO_FORMAT;
  data[1] = 2;
  data[2] = 0xCB;
  data[4] = 0x5B;
  data[5] = 0x51;
  data[8] = 60;
  for (int i = 0; i < ALO_ENSO_BEATS; i++) {
    data[12 + i] = (uint8_t)i;
  }
}

PBL_TEST(alo_wire, enso) {
  uint8_t data[ALO_ENSO_LEN + 1] = {};
  struct alo_enso enso;

  prv_enso(data);
  pbl_test_assert(alo_wire_get_enso(data, ALO_ENSO_LEN, &enso));
  pbl_test_assert_eq(enso.style, 2);
  pbl_test_assert_eq(enso.accent, 0xCB);
  pbl_test_assert_eq(enso.day, 0x515B);
  pbl_test_assert_eq(enso.ttl_min, 60);
  pbl_test_assert_eq(enso.beats[47], 47);
}

PBL_TEST(alo_wire, enso_refuses_anything_else) {
  static const struct {
    uint8_t offset;
    uint8_t value;
  } s_bad[] = {
    {0, 2},                    // Another format
    {1, 3},                    // No such style
    {3, 1},                    // Reserved: no room for anything but the chord
    {10, 1},  {11, 1}, {8, 0}, // Stale at once
    {9, 0x06}                  // More than a day
  };
  uint8_t data[ALO_ENSO_LEN + 1] = {};
  struct alo_enso enso;

  for (size_t i = 0; i < sizeof(s_bad) / sizeof(s_bad[0]); i++) {
    prv_enso(data);
    data[s_bad[i].offset] = s_bad[i].value;
    pbl_test_assert(!alo_wire_get_enso(data, ALO_ENSO_LEN, &enso));
  }
  prv_enso(data);
  pbl_test_assert(!alo_wire_get_enso(data, ALO_ENSO_LEN - 1, &enso));
  pbl_test_assert(!alo_wire_get_enso(data, ALO_ENSO_LEN + 1, &enso));
  pbl_test_assert(!alo_wire_get_enso(data, 0, &enso));
}
