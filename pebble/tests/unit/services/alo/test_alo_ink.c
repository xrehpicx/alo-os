/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <pbl_test.h>
#include <services/alo/alo_ink.h>

static struct alo_ink_well s_well;

PBL_TEST_SETUP(alo_ink) {
  memset(&s_well, 0, sizeof(s_well));
}

PBL_TEST_TEARDOWN(alo_ink) {
}

PBL_TEST(alo_ink, a_morning) {
  for (uint16_t minute = 480; minute < 510; minute++) {
    alo_ink_add(&s_well, 20449, minute, ALO_BODY_WALKING, 20000);
  }
  for (uint16_t minute = 510; minute < 540; minute++) {
    alo_ink_add(&s_well, 20449, minute, ALO_BODY_STILL, 200);
  }
  pbl_test_assert_eq(s_well.ink.motion[16], 15);
  pbl_test_assert_eq(s_well.ink.light[16], 15);
  pbl_test_assert_eq(s_well.ink.motion[17], 3);
  pbl_test_assert_eq(s_well.ink.light[17], 8);
  pbl_test_assert_eq(s_well.ink.motion[18], 0);
  // A new day starts on white paper.
  alo_ink_add(&s_well, 20450, 0, ALO_BODY_ASLEEP, 0);
  pbl_test_assert_eq(s_well.ink.motion[16], 0);
  pbl_test_assert_eq(s_well.ink.motion[0], 1);
}

PBL_TEST(alo_ink, nobody_draws) {
  alo_ink_add(&s_well, 1, 60, ALO_BODY_OFF_WRIST, 100);
  alo_ink_add(&s_well, 1, 61, ALO_BODY_ON_CHARGER, 100);
  alo_ink_add(&s_well, 1, 62, ALO_BODY_UNKNOWN, 100);
  pbl_test_assert_eq(s_well.ink.motion[2], 0);
}

PBL_TEST(alo_ink, light_steps) {
  pbl_test_assert_eq(alo_ink_light(0), 0);
  pbl_test_assert_eq(alo_ink_light(1), 1);
  pbl_test_assert_eq(alo_ink_light(500), 9);
  pbl_test_assert_eq(alo_ink_light(UINT32_MAX), 15);
}
