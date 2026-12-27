/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <pbl_test.h>
#include <services/alo/alo_guard.h>

static struct alo_wet_glass s_glass;
static uint64_t s_now;

PBL_TEST_SETUP(alo_guard) {
  memset(&s_glass, 0, sizeof(s_glass));
  s_now = 5000;
}

PBL_TEST_TEARDOWN(alo_guard) {
}

static void prv_move(int x, int y) {
  s_now += 15;
  alo_wet_glass_touch(&s_glass, true, (int16_t)x, (int16_t)y, s_now);
}

static void prv_lift(void) {
  s_now += 15;
  alo_wet_glass_touch(&s_glass, false, 0, 0, s_now);
}

static void prv_splash(int jumps) {
  for (int i = 0; i <= jumps; i++) {
    prv_move((i % 2) ? 180 : 60, 100 + (3 * i));
  }
  prv_lift();
}

PBL_TEST(alo_guard, fingers_are_dry) {
  // Swipes, as fast as they get.
  for (int swipe = 0; swipe < 10; swipe++) {
    for (int i = 0; i < 5; i++) {
      prv_move(130, 220 - (i * 45));
    }
    prv_lift();
    s_now += 100;
  }
  // Double taps, not quite on the same spot.
  for (int tap = 0; tap < 20; tap++) {
    prv_move(100 + (tap % 2) * 15, 120);
    prv_move(101 + (tap % 2) * 15, 121);
    prv_lift();
    s_now += 70;
  }
  // Two thumbs that take turns on a game.
  for (int tap = 0; tap < 20; tap++) {
    prv_move((tap % 2) ? 40 : 200, 120);
    prv_lift();
    s_now += 90;
  }
  pbl_test_assert(!alo_wet_glass_is_wet(&s_glass, s_now));
}

PBL_TEST(alo_guard, water_jumps_about) {
  prv_splash(2);
  pbl_test_assert(!alo_wet_glass_is_wet(&s_glass, s_now));
  prv_splash(4);
  pbl_test_assert(alo_wet_glass_is_wet(&s_glass, s_now));
  // It takes a while to dry, and each drop starts that over.
  s_now += 7000;
  pbl_test_assert(alo_wet_glass_is_wet(&s_glass, s_now));
  prv_splash(1);
  s_now += 7000;
  pbl_test_assert(alo_wet_glass_is_wet(&s_glass, s_now));
  s_now += 1100;
  pbl_test_assert(!alo_wet_glass_is_wet(&s_glass, s_now));
}

PBL_TEST(alo_guard, drops_that_lift_and_land) {
  for (int i = 0; i < 6; i++) {
    prv_move((i * 97) % 240, (i * 61) % 220);
    prv_lift();
  }
  pbl_test_assert(alo_wet_glass_is_wet(&s_glass, s_now));
}

PBL_TEST(alo_guard, jumps_far_apart_are_no_burst) {
  for (int i = 0; i < 10; i++) {
    prv_splash(1);
    s_now += 1500;
  }
  pbl_test_assert(!alo_wet_glass_is_wet(&s_glass, s_now));
}

PBL_TEST(alo_guard, own_haptics) {
  pbl_test_assert(alo_haptics_spoil(40, 0));
  pbl_test_assert(alo_haptics_spoil(0, 0));
  pbl_test_assert(alo_haptics_spoil(0, ALO_HAPTICS_RING_MS - 1));
  pbl_test_assert(!alo_haptics_spoil(0, ALO_HAPTICS_RING_MS));
  // It never vibrated since it started.
  pbl_test_assert(!alo_haptics_spoil(0, UINT32_MAX));
}

PBL_TEST(alo_guard, left_the_phone) {
  struct alo_left_phone l = {};

  // A walk with the phone in the pocket.
  pbl_test_assert(!alo_left_phone_follow(&l, true, 60000, s_now));
  alo_left_phone_lost(&l, s_now);
  pbl_test_assert(!alo_left_phone_follow(&l, true, 5000, s_now + 5000));
  pbl_test_assert(!alo_left_phone_follow(&l, true, 5000, s_now + 10000));
  pbl_test_assert(alo_left_phone_follow(&l, true, 5000, s_now + 15000));
  // Told once.
  pbl_test_assert(!alo_left_phone_follow(&l, true, 60000, s_now + 75000));
}

PBL_TEST(alo_guard, not_left_the_phone) {
  struct alo_left_phone l = {};

  // To the kitchen and back.
  alo_left_phone_lost(&l, s_now);
  pbl_test_assert(!alo_left_phone_follow(&l, true, 10000, s_now + 10000));
  pbl_test_assert(!alo_left_phone_follow(&l, false, 5000, s_now + 15000));
  pbl_test_assert(!alo_left_phone_follow(&l, true, 10000, s_now + 25000));
  alo_left_phone_found(&l);
  pbl_test_assert(!alo_left_phone_follow(&l, true, 10000, s_now + 35000));
  // The phone ran empty an hour before the walk.
  alo_left_phone_lost(&l, s_now);
  pbl_test_assert(!alo_left_phone_follow(&l, false, 5000, s_now + 3600000));
  pbl_test_assert(!alo_left_phone_follow(&l, true, 60000, s_now + 3660000));
}

PBL_TEST(alo_guard, a_palm_and_a_pillow) {
  pbl_test_assert(!alo_palm_is_meant(s_now, s_now + 900));
  pbl_test_assert(alo_palm_is_meant(s_now, s_now + 1000));
  pbl_test_assert(alo_palm_is_meant(s_now, s_now + 4000));
  pbl_test_assert(!alo_palm_is_meant(s_now, s_now + 60000));
  // One that lifts without having come down.
  pbl_test_assert(!alo_palm_is_meant(0, s_now));
}
