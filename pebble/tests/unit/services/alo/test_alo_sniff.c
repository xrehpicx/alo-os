/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include <fvad.h>
#include <pbl_test.h>
#include <pebble/services/alo/alo_wire.h>
#include <services/alo/alo_sniff.h>

static struct alo_sniff s_sniff;

static const struct alo_listen_gate s_open = {
  .session_v2 = true,
  .phone_state = ALO_PHONE_AMBIENT | ALO_PHONE_WATCH_MIC,
  .worn = true,
};

PBL_TEST_SETUP(alo_sniff) {
  alo_sniff_begin(&s_sniff);
}

PBL_TEST_TEARDOWN(alo_sniff) {
}

PBL_TEST(alo_sniff, every_condition_counts) {
  struct alo_listen_gate gate = s_open;

  pbl_test_assert(alo_listen_is_allowed(&gate));
  // Nothing said anything: closed.
  pbl_test_assert(!alo_listen_is_allowed(&(struct alo_listen_gate){}));

#define SHUT(_field, _value) \
  gate = s_open;             \
  gate._field = (_value);    \
  pbl_test_assert(!alo_listen_is_allowed(&gate))

  SHUT(locked, true);
  SHUT(ghost, true);
  SHUT(session_v2, false);
  SHUT(worn, false);
  SHUT(asleep, true);
  SHUT(charging, true);
  SHUT(off_the_record, true);
  SHUT(recording, true);
  SHUT(phone_state, 0);
  SHUT(phone_state, ALO_PHONE_AMBIENT);
  SHUT(phone_state, ALO_PHONE_WATCH_MIC);
  SHUT(phone_state, ALO_PHONE_MEETING | ALO_PHONE_ASK | ALO_PHONE_WATCH_MIC);
  SHUT(phone_state, ALO_PHONE_AMBIENT | ALO_PHONE_WATCH_MIC | ALO_PHONE_PAUSED);
}

PBL_TEST(alo_sniff, quiet_room) {
  for (int i = 0; i < ALO_SNIFF_FRAMES - 1; i++) {
    pbl_test_assert_eq(alo_sniff_frame(&s_sniff, i < 2, false), ALO_SNIFF_MORE);
  }
  pbl_test_assert_eq(alo_sniff_frame(&s_sniff, false, false), ALO_SNIFF_CLOSE);
}

PBL_TEST(alo_sniff, something_at_the_end_is_heard_out) {
  // It begins with the last frame, and goes on...
  for (int i = 0; i < ALO_SNIFF_FRAMES - 1; i++) {
    (void)alo_sniff_frame(&s_sniff, false, false);
  }
  for (int i = 0; i < ALO_SNIFF_LATCH - 1; i++) {
    pbl_test_assert_eq(alo_sniff_frame(&s_sniff, true, false), ALO_SNIFF_MORE);
  }
  pbl_test_assert_eq(alo_sniff_frame(&s_sniff, true, false), ALO_SNIFF_SPEECH);
  pbl_test_assert(s_sniff.frames <= ALO_SNIFF_FRAMES_MAX);
  // ...or not.
  alo_sniff_begin(&s_sniff);
  for (int i = 0; i < ALO_SNIFF_FRAMES; i++) {
    pbl_test_assert_eq(alo_sniff_frame(&s_sniff, true, false), ALO_SNIFF_MORE);
  }
  pbl_test_assert_eq(alo_sniff_frame(&s_sniff, false, false), ALO_SNIFF_CLOSE);
}

static void prv_latch(void) {
  for (int i = 0; i < ALO_SNIFF_LATCH - 1; i++) {
    pbl_test_assert_eq(alo_sniff_frame(&s_sniff, true, false), ALO_SNIFF_MORE);
  }
  pbl_test_assert_eq(alo_sniff_frame(&s_sniff, true, false), ALO_SNIFF_SPEECH);
}

// With the detector itself.
PBL_TEST(alo_sniff, a_click_is_not_speech) {
  static int16_t s_click[320] = {8000};
  static int16_t s_silence[320];
  static int16_t s_tone[320];
  Fvad *vad = fvad_new();

  pbl_test_assert(vad != nullptr);
  pbl_test_assert_eq(fvad_set_mode(vad, 3), 0);
  pbl_test_assert_eq(fvad_set_sample_rate(vad, 16000), 0);
  for (int i = 0; i < 320; i++) {
    s_tone[i] = (i % 40 < 20) ? 8000 : -8000;
  }

  enum alo_sniff_result result = ALO_SNIFF_MORE;
  for (int i = 0; result == ALO_SNIFF_MORE; i++) {
    result =
        alo_sniff_frame(&s_sniff, fvad_process(vad, i == 0 ? s_click : s_silence, 320) == 1, false);
  }
  pbl_test_assert_eq(result, ALO_SNIFF_CLOSE);

  alo_sniff_begin(&s_sniff);
  result = ALO_SNIFF_MORE;
  while (result == ALO_SNIFF_MORE) {
    result = alo_sniff_frame(&s_sniff, fvad_process(vad, s_tone, 320) == 1, false);
  }
  pbl_test_assert_eq(result, ALO_SNIFF_SPEECH);
  fvad_free(vad);
}

static int prv_frames_until_quiet(void) {
  int frames = 1;
  while (alo_sniff_frame(&s_sniff, false, false) != ALO_SNIFF_QUIET) {
    frames++;
    pbl_test_assert(frames < 5000);
  }
  return frames;
}

PBL_TEST(alo_sniff, holds_20_seconds) {
  prv_latch();
  pbl_test_assert_eq(prv_frames_until_quiet(), 20000 / ALO_SNIFF_FRAME_MS);

  alo_sniff_begin(&s_sniff);
  prv_latch();
  for (int i = 0; i < 900; i++) {
    pbl_test_assert_eq(alo_sniff_frame(&s_sniff, false, false), ALO_SNIFF_MORE);
  }
  // An answer starts it over. A cough does not.
  for (int i = 0; i < ALO_SNIFF_LATCH; i++) {
    (void)alo_sniff_frame(&s_sniff, true, false);
  }
  pbl_test_assert_eq(prv_frames_until_quiet(), 1000);

  alo_sniff_begin(&s_sniff);
  prv_latch();
  for (int i = 0; i < 900; i++) {
    (void)alo_sniff_frame(&s_sniff, false, false);
  }
  for (int i = 0; i < 4; i++) {
    (void)alo_sniff_frame(&s_sniff, true, false);
  }
  pbl_test_assert_eq(prv_frames_until_quiet(), 96);
}

PBL_TEST(alo_sniff, own_vibration_is_not_speech) {
  for (int i = 0; i < ALO_SNIFF_FRAMES - 1; i++) {
    pbl_test_assert_eq(alo_sniff_frame(&s_sniff, true, true), ALO_SNIFF_MORE);
  }
  pbl_test_assert_eq(alo_sniff_frame(&s_sniff, true, true), ALO_SNIFF_CLOSE);

  // Nor does it keep the microphone on.
  alo_sniff_begin(&s_sniff);
  prv_latch();
  int frames = 1;
  while (alo_sniff_frame(&s_sniff, true, true) != ALO_SNIFF_QUIET) {
    frames++;
    pbl_test_assert(frames < 5000);
  }
  pbl_test_assert_eq(frames, 1000);
}
