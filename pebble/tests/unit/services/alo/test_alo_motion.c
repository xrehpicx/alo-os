/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! Body states and arm gestures, on motion made up here. It shows that the rules do what they say,
//! not that they are right for a real wrist.

#include <stdlib.h>
#include <string.h>

#include <pbl_test.h>
#include <services/alo/alo_motion.h>

static struct alo_motion s_m;
static uint32_t s_events;

static int prv_noise(int max) {
  return (max == 0) ? 0 : (rand() % (2 * max + 1)) - max;
}

static void prv_sample(int x, int y, int z) {
  const struct alo_motion_sample a = {(int16_t)x, (int16_t)y, (int16_t)z};
  s_events |= alo_motion_feed(&s_m, &a);
}

// Holds a pose, trembling by `noise` mg.
static void prv_hold(int x, int y, int z, int noise, int samples) {
  for (int i = 0; i < samples; i++) {
    prv_sample(x + prv_noise(noise), y + prv_noise(noise), z + prv_noise(noise));
  }
}

static void prv_seconds(int x, int y, int z, int noise, int seconds) {
  prv_hold(x, y, z, noise, seconds * ALO_MOTION_HZ);
}

// Two steps a second, with the arm hanging.
static void prv_walk(int seconds) {
  for (int i = 0; i < seconds * ALO_MOTION_HZ; i++) {
    static const int s_step[] = {0, 150, 260, 150, 0, -60, -120, -150, -150, -120, -60, 0};
    prv_sample(950 + s_step[i % 12], 100 + prv_noise(20), -200 + prv_noise(20));
  }
}

// A 5 Hz vibration, with the arm on the lap.
static void prv_ride(int seconds) {
  for (int i = 0; i < seconds * ALO_MOTION_HZ; i++) {
    static const int s_wave[] = {0, 28, 18, -18, -28};
    prv_sample(300, -300, -900 + s_wave[i % 5]);
  }
}

static uint32_t prv_take(void) {
  const uint32_t events = s_events;
  s_events = 0;
  return events;
}

static void prv_wear(void) {
  prv_seconds(200, -300, -900, 200, 14);
  pbl_test_assert(alo_motion_is_worn(&s_m));
  (void)prv_take();
}

PBL_TEST_SETUP(alo_motion) {
  srand(1);
  alo_motion_init(&s_m);
  s_events = 0;
}

PBL_TEST_TEARDOWN(alo_motion) {
}

// ---- On the wrist, or not ----

PBL_TEST(alo_motion, unknown_is_not_worn) {
  pbl_test_assert(!alo_motion_is_worn(&s_m));
  pbl_test_assert_eq(alo_motion_body(&s_m), ALO_BODY_UNKNOWN);
  prv_seconds(0, 0, -1000, 2, 30);
  pbl_test_assert(!alo_motion_is_worn(&s_m));
  // Neither is a wear sensor that has nothing to say.
  (void)alo_motion_set_wear(&s_m, ALO_WEAR_UNKNOWN);
  pbl_test_assert(!alo_motion_is_worn(&s_m));
  prv_wear();
}

PBL_TEST(alo_motion, on_a_table) {
  prv_wear();
  prv_seconds(20, 10, -1000, 2, 70);
  pbl_test_assert(alo_motion_is_worn(&s_m));
  prv_seconds(20, 10, -1000, 2, 20);
  pbl_test_assert(!alo_motion_is_worn(&s_m));
  pbl_test_assert_eq(alo_motion_body(&s_m), ALO_BODY_OFF_WRIST);
  pbl_test_assert((prv_take() & (ALO_MOTION_WORN | ALO_MOTION_BODY)) ==
                  (ALO_MOTION_WORN | ALO_MOTION_BODY));
  // Somebody walks by the table: that is no wrist.
  prv_seconds(20, 10, -1000, 15, 30);
  pbl_test_assert(!alo_motion_is_worn(&s_m));
  prv_wear();
}

PBL_TEST(alo_motion, face_down_on_a_table) {
  prv_wear();
  prv_seconds(0, 0, 1000, 2, 90);
  pbl_test_assert(!alo_motion_is_worn(&s_m));
}

PBL_TEST(alo_motion, a_wrist_at_rest_is_not_a_table) {
  prv_wear();
  // It trembles...
  prv_seconds(20, 10, -1000, 12, 200);
  pbl_test_assert(alo_motion_is_worn(&s_m));
  // ...or it drifts, too slowly for a tremor to show.
  for (int i = 0; i < 300; i++) {
    prv_seconds(20 + (i / 4), 10, -1000, 2, 1);
  }
  pbl_test_assert(alo_motion_is_worn(&s_m));
}

PBL_TEST(alo_motion, wear_sensor_fails_closed) {
  prv_wear();
  // Fresh and sure, it outweighs a very quiet wrist.
  (void)alo_motion_set_wear(&s_m, ALO_WEAR_WORN);
  prv_seconds(0, 0, -1000, 2, 90);
  pbl_test_assert(alo_motion_is_worn(&s_m));
  // Unknown outweighs nothing.
  (void)alo_motion_set_wear(&s_m, ALO_WEAR_UNKNOWN);
  prv_seconds(0, 0, -1000, 2, 2);
  pbl_test_assert(!alo_motion_is_worn(&s_m));
  // Off is off at once, whatever the arm does.
  (void)alo_motion_set_wear(&s_m, ALO_WEAR_WORN);
  pbl_test_assert(alo_motion_is_worn(&s_m));
  s_events |= alo_motion_set_wear(&s_m, ALO_WEAR_OFF);
  pbl_test_assert(!alo_motion_is_worn(&s_m));
  prv_seconds(200, -300, -900, 200, 10);
  pbl_test_assert(!alo_motion_is_worn(&s_m));
}

PBL_TEST(alo_motion, charger) {
  prv_wear();
  s_events |= alo_motion_set_charging(&s_m, true);
  pbl_test_assert_eq(alo_motion_body(&s_m), ALO_BODY_ON_CHARGER);
  pbl_test_assert(!alo_motion_is_worn(&s_m));
  prv_seconds(200, -300, -900, 200, 5);
  pbl_test_assert_eq(alo_motion_body(&s_m), ALO_BODY_ON_CHARGER);
  (void)alo_motion_set_charging(&s_m, false);
  pbl_test_assert(!alo_motion_is_worn(&s_m));
  prv_wear();
}

// ---- Chapters ----

PBL_TEST(alo_motion, walking_and_halting) {
  prv_wear();
  prv_walk(12);
  pbl_test_assert_eq(alo_motion_body(&s_m), ALO_BODY_WALKING);
  pbl_test_assert(alo_motion_is_walking(&s_m));
  // A short walk leads nowhere in particular.
  prv_seconds(950, 100, -200, 10, 8);
  pbl_test_assert_eq(alo_motion_body(&s_m), ALO_BODY_ON_FEET);
  pbl_test_assert(!(prv_take() & ALO_MOTION_HALTED));

  prv_walk(200);
  prv_seconds(950, 100, -200, 10, 8);
  pbl_test_assert(!alo_motion_is_walking(&s_m));
  pbl_test_assert(prv_take() & ALO_MOTION_HALTED);
}

PBL_TEST(alo_motion, waving_is_not_walking) {
  prv_wear();
  for (int i = 0; i < 300; i++) {
    prv_seconds(300, -300, -850, 250, 1);
    pbl_test_assert(alo_motion_body(&s_m) != ALO_BODY_WALKING);
  }
}

PBL_TEST(alo_motion, in_transit) {
  prv_wear();
  prv_ride(150);
  pbl_test_assert(alo_motion_body(&s_m) != ALO_BODY_IN_TRANSIT);
  prv_ride(60);
  pbl_test_assert_eq(alo_motion_body(&s_m), ALO_BODY_IN_TRANSIT);
  // A red light does not end the ride. Getting off does.
  prv_seconds(300, -300, -900, 3, 15);
  pbl_test_assert_eq(alo_motion_body(&s_m), ALO_BODY_IN_TRANSIT);
  prv_walk(12);
  pbl_test_assert_eq(alo_motion_body(&s_m), ALO_BODY_WALKING);
}

PBL_TEST(alo_motion, still_and_asleep) {
  prv_wear();
  prv_seconds(300, -400, -860, 12, 60);
  pbl_test_assert_eq(alo_motion_body(&s_m), ALO_BODY_STILL);
  pbl_test_assert(alo_motion_set_asleep(&s_m, true) & ALO_MOTION_BODY);
  pbl_test_assert_eq(alo_motion_body(&s_m), ALO_BODY_ASLEEP);
  pbl_test_assert_eq(alo_wire_body(alo_motion_body(&s_m)), ALO_BODY_STILL);
  (void)alo_motion_set_asleep(&s_m, false);
  pbl_test_assert_eq(alo_motion_body(&s_m), ALO_BODY_STILL);
}

PBL_TEST(alo_motion, typing) {
  prv_wear();
  prv_seconds(50, -100, -990, 25, 50);
  pbl_test_assert(alo_motion_is_typing(&s_m));
  pbl_test_assert(prv_take() & ALO_MOTION_TYPING);
  // Pausing to think does not end it, leaving the desk does.
  prv_seconds(50, -100, -990, 3, 10);
  pbl_test_assert(alo_motion_is_typing(&s_m));
  prv_walk(60);
  pbl_test_assert(!alo_motion_is_typing(&s_m));
}

// ---- Gestures ----

static void prv_raise(void) {
  prv_hold(100, -300, -950, 10, 10);
  prv_hold(100, -970, -150, 15, 20);
}

PBL_TEST(alo_motion, raise_and_drop) {
  prv_wear();
  prv_raise();
  pbl_test_assert(prv_take() & ALO_MOTION_RAISED);
  // Once for each time, however long it stays.
  prv_hold(100, -970, -150, 15, 200);
  pbl_test_assert_eq(prv_take() & (ALO_MOTION_RAISED | ALO_MOTION_DROPPED), 0);
  // A look at the screen while speaking is not the end.
  prv_hold(100, -600, -750, 15, 12);
  pbl_test_assert_eq(prv_take() & ALO_MOTION_DROPPED, 0);
  prv_hold(980, -50, -100, 15, 10);
  pbl_test_assert(prv_take() & ALO_MOTION_DROPPED);
  prv_hold(980, -50, -100, 15, 50);
  pbl_test_assert_eq(prv_take() & ALO_MOTION_DROPPED, 0);
  prv_raise();
  pbl_test_assert(prv_take() & ALO_MOTION_RAISED);
}

PBL_TEST(alo_motion, not_a_raise) {
  // Looking at the time, at 45 degrees.
  prv_wear();
  prv_hold(100, -300, -950, 10, 10);
  prv_hold(50, -700, -700, 15, 60);
  pbl_test_assert_eq(prv_take() & ALO_MOTION_RAISED, 0);
  // Passing by.
  prv_hold(100, -300, -950, 10, 20);
  prv_hold(100, -970, -150, 15, 8);
  prv_hold(100, -300, -950, 10, 20);
  pbl_test_assert_eq(prv_take() & ALO_MOTION_RAISED, 0);
  // Shaking.
  prv_hold(100, -970, -150, 350, 40);
  pbl_test_assert_eq(prv_take() & ALO_MOTION_RAISED, 0);
}

PBL_TEST(alo_motion, no_raise_off_the_wrist) {
  // Picked up from the table and held up to be looked at, however the seconds fall.
  for (int offset = 0; offset < ALO_MOTION_HZ; offset++) {
    prv_seconds(0, 0, -1000, 2, 90);
    prv_hold(0, 0, -1000, 2, offset);
    prv_seconds(100, -300, -950, 200, 3);
    prv_raise();
    pbl_test_assert_eq(prv_take() & ALO_MOTION_RAISED, 0);
  }
}

static void prv_twist(int samples) {
  prv_hold(100, -970, -150, 5, 6);
  prv_hold(100, 100, -970, 5, samples);
  prv_hold(100, -970, -150, 5, 6);
}

PBL_TEST(alo_motion, flick) {
  prv_wear();
  prv_raise();
  prv_hold(100, -970, -150, 5, 30);
  (void)prv_take();
  prv_twist(5);
  pbl_test_assert(prv_take() & ALO_MOTION_FLICKED);
  // It must not end the recording as a dropped arm.
  pbl_test_assert(s_m.at_mouth);
}

PBL_TEST(alo_motion, not_a_flick) {
  prv_wear();
  // Turned over and kept there.
  prv_hold(100, -970, -150, 5, 30);
  prv_hold(100, 100, -970, 5, 60);
  pbl_test_assert_eq(prv_take() & ALO_MOTION_FLICKED, 0);
  // An arm that swings turns along X.
  for (int i = 0; i < 6; i++) {
    prv_hold(980, 0, -100, 5, 5);
    prv_hold(-300, -700, -600, 5, 5);
  }
  pbl_test_assert_eq(prv_take() & ALO_MOTION_FLICKED, 0);
}

PBL_TEST(alo_motion, own_vibration_is_skipped) {
  prv_wear();
  prv_raise();
  (void)prv_take();
  // The motor would look like anything. Skipped, it looks like nothing.
  for (int i = 0; i < 25; i++) {
    alo_motion_skip(&s_m);
  }
  prv_hold(100, -970, -150, 5, 30);
  pbl_test_assert_eq(prv_take() & (ALO_MOTION_FLICKED | ALO_MOTION_DROPPED | ALO_MOTION_RAISED), 0);
}
