/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! Who gets the microphone with the Privacy Lock, Ghost Mode and watchfaces: see test_mic_manager
//! for the rest.

#include <fake_mutex.h>
#include <pbl_test.h>
#include <pebble/process_management/app_manager.h>
#include <pebble/services/mic_manager.h>
#include <pebble/ui/modals/modal_manager.h>
#include <services/mic_manager/mic_source.h>
#include <stubs_logging.h>

static bool s_mic_running;
static bool s_low_power;
bool mic_source_start(MicDataHandlerCB handler, void *context, int16_t *buffer, size_t buffer_len,
                      bool low_power) {
  s_mic_running = true;
  s_low_power = low_power;
  return true;
}
void mic_source_stop(void) {
  s_mic_running = false;
}

static bool s_banner_visible;
void mic_banner_show(void) {
  s_banner_visible = true;
}
void mic_banner_hide(void) {
  s_banner_visible = false;
}

static bool s_locked;
static bool s_ghost;
static bool s_face_mic;
static bool s_engaged;
bool alo_allows_microphone(void) {
  return !s_locked;
}
bool alo_allows_recording(void) {
  return !s_locked && !s_ghost;
}
bool alo_watchface_mic_is_enabled(void) {
  return s_face_mic && alo_allows_recording();
}
static bool s_dot;
bool alo_is_listening(void) {
  return s_dot;
}
bool touch_session_is_engaged(void) {
  return s_engaged;
}

static bool s_watchface;
bool app_manager_is_watchface_running(void) {
  return s_watchface;
}
const PebbleProcessMd *app_manager_get_current_app_md(void) {
  static const PebbleProcessMd s_md;
  return &s_md;
}
bool modal_manager_get_enabled(void) {
  return false;
}

static void prv_samples(int16_t *samples, size_t count, void *context) {
}

static int s_preempted;
static void prv_preempted(void *context) {
  s_preempted++;
}

static bool prv_acquire(MicClient client) {
  static int16_t s_buffer[320];
  return mic_manager_acquire(client, prv_samples, nullptr, s_buffer, 320, prv_preempted, nullptr);
}

PBL_TEST_SETUP(mic_manager_alo) {
  fake_mutex_reset(false);
  s_mic_running = false;
  s_banner_visible = false;
  s_locked = false;
  s_ghost = false;
  s_dot = false;
  s_face_mic = false;
  s_engaged = false;
  s_watchface = false;
  s_preempted = 0;
  mic_manager_init();
}

PBL_TEST_TEARDOWN(mic_manager_alo) {
  fake_mutex_assert_all_unlocked();
}

PBL_TEST(mic_manager_alo, nobody_while_locked) {
  s_locked = true;
  pbl_test_assert(!prv_acquire(MicClientAppStream));
  pbl_test_assert(!prv_acquire(MicClientAppCapture));
  pbl_test_assert(!prv_acquire(MicClientAlo));
  pbl_test_assert(!prv_acquire(MicClientVoiceDictation));
  pbl_test_assert(!mic_manager_reserve(MicClientAppStream));
  pbl_test_assert(!s_mic_running);
}

PBL_TEST(mic_manager_alo, only_dictation_in_ghost_mode) {
  s_ghost = true;
  pbl_test_assert(!prv_acquire(MicClientAppStream));
  pbl_test_assert(!prv_acquire(MicClientAlo));
  pbl_test_assert(prv_acquire(MicClientVoiceDictation));
}

PBL_TEST(mic_manager_alo, lock_takes_it_from_whoever_has_it) {
  static const MicClient s_clients[] = {
    MicClientVoiceDictation, MicClientAppStream, MicClientAppCapture, MicClientAlo
  };

  for (int i = 0; i < 4; i++) {
    s_locked = false;
    pbl_test_assert(prv_acquire(s_clients[i]));
    mic_manager_stop_forbidden();
    pbl_test_assert(s_mic_running);
    s_locked = true;
    mic_manager_stop_forbidden();
    pbl_test_assert(!s_mic_running);
    pbl_test_assert(!s_banner_visible);
    pbl_test_assert_eq(s_preempted, i + 1);
    pbl_test_assert_eq(mic_manager_get_owner(), MicClientNone);
  }
  mic_manager_stop_forbidden();
  pbl_test_assert_eq(s_preempted, 4);
}

PBL_TEST(mic_manager_alo, ghost_mode_takes_it_from_apps_only) {
  pbl_test_assert(prv_acquire(MicClientVoiceDictation));
  s_ghost = true;
  mic_manager_stop_forbidden();
  pbl_test_assert(s_mic_running);
  mic_manager_release(MicClientVoiceDictation);

  s_ghost = false;
  pbl_test_assert(prv_acquire(MicClientAppCapture));
  s_ghost = true;
  mic_manager_stop_forbidden();
  pbl_test_assert(!s_mic_running);
  pbl_test_assert_eq(s_preempted, 1);
}

// alo has a bar of its own, over more than the app.
PBL_TEST(mic_manager_alo, banner_is_for_apps) {
  pbl_test_assert(prv_acquire(MicClientAlo));
  pbl_test_assert(!s_banner_visible);
  mic_manager_release(MicClientAlo);
  pbl_test_assert(prv_acquire(MicClientAppStream));
  pbl_test_assert(s_banner_visible);
}

PBL_TEST(mic_manager_alo, watchface_needs_consent_and_a_hand) {
  s_watchface = true;
  pbl_test_assert_eq(mic_manager_check_app(PebbleTask_App), MicManagerAppWatchface);
  s_face_mic = true;
  pbl_test_assert_eq(mic_manager_check_app(PebbleTask_App), MicManagerAppWatchface);
  s_engaged = true;
  pbl_test_assert_eq(mic_manager_check_app(PebbleTask_App), MicManagerAppOk);
  pbl_test_assert_eq(mic_manager_check_app(PebbleTask_Worker), MicManagerAppNotForeground);
  s_ghost = true;
  pbl_test_assert_eq(mic_manager_check_app(PebbleTask_App), MicManagerAppWatchface);
  s_ghost = false;
  s_locked = true;
  pbl_test_assert_eq(mic_manager_check_app(PebbleTask_App), MicManagerAppWatchface);
}

PBL_TEST(mic_manager_alo, ambient_needs_its_dot) {
  pbl_test_assert(!prv_acquire(MicClientAloAmbient));
  s_dot = true;
  pbl_test_assert(prv_acquire(MicClientAloAmbient));
  pbl_test_assert(s_low_power);
  // The dot says so already.
  pbl_test_assert(!s_banner_visible);
  // The dot is gone: so is the microphone.
  s_dot = false;
  mic_manager_stop_forbidden();
  pbl_test_assert(!s_mic_running);

  s_dot = true;
  s_locked = true;
  pbl_test_assert(!prv_acquire(MicClientAloAmbient));
  s_locked = false;
  s_ghost = true;
  pbl_test_assert(!prv_acquire(MicClientAloAmbient));
}

PBL_TEST(mic_manager_alo, lock_and_ghost_mode_take_it_from_ambient) {
  s_dot = true;
  pbl_test_assert(prv_acquire(MicClientAloAmbient));
  s_locked = true;
  mic_manager_stop_forbidden();
  pbl_test_assert(!s_mic_running);
  s_locked = false;
  pbl_test_assert(prv_acquire(MicClientAloAmbient));
  s_ghost = true;
  mic_manager_stop_forbidden();
  pbl_test_assert(!s_mic_running);
}

PBL_TEST(mic_manager_alo, ambient_gives_way_to_anyone) {
  static const MicClient s_clients[] = {
    MicClientVoiceDictation, MicClientAppStream, MicClientAppCapture, MicClientAlo
  };

  s_dot = true;
  for (int i = 0; i < 4; i++) {
    pbl_test_assert(prv_acquire(MicClientAloAmbient));
    // It listens all day, which is no reason to call the microphone busy.
    pbl_test_assert(!mic_manager_is_busy());
    pbl_test_assert(prv_acquire(s_clients[i]));
    pbl_test_assert_eq(s_preempted, i + 1);
    pbl_test_assert(!s_low_power);
    pbl_test_assert(mic_manager_is_busy());
    // And takes it from nobody.
    pbl_test_assert(!prv_acquire(MicClientAloAmbient));
    pbl_test_assert_eq(mic_manager_get_owner(), s_clients[i]);
    mic_manager_release(s_clients[i]);
  }
}

PBL_TEST(mic_manager_alo, a_reservation_holds_against_ambient) {
  s_dot = true;
  pbl_test_assert(prv_acquire(MicClientAloAmbient));
  pbl_test_assert(mic_manager_reserve(MicClientAppStream));
  pbl_test_assert(!prv_acquire(MicClientAppCapture));
  pbl_test_assert(prv_acquire(MicClientAppStream));
  mic_manager_release(MicClientAppStream);
  mic_manager_set_dictation_active(true);
  pbl_test_assert(!prv_acquire(MicClientAloAmbient));
  mic_manager_set_dictation_active(false);
}
