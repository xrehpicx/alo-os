/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! What the integration tests look at. Release builds have no shell.

#include "alo_private.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <pbl/kernel/delay.h>
#include <pbl/shell/shell.h>
#include <pbl/util/math.h>

#include <pebble/popups/alo_ui.h>
#include <pebble/services/alo/alo.h>
#include <pebble/services/mic_manager.h>
#include <pebble/services/touch/touch.h>

static int prv_cmd_alo(const struct pbl_shell *sh, size_t argc, char **argv) {
  struct alo_enso enso;
  char line[ALO_LINE_MAX_LEN + 1];

  pbl_shell_print(sh, "paired=%d connected=%d locked=%d ghost=%d recording=%d enso=%d phone=%u",
                  alo_is_paired(), alo_is_connected(), alo_is_locked(), alo_is_ghost(),
                  alo_is_recording(), alo_get_enso(&enso), alo_get_phone_state());
  pbl_shell_print(sh, "listening=%d dot=%d captures=%d typing=%d line0=%d line1=%d mic=%d",
                  (int)alo_listen_state(), alo_is_listening(), alo_captures(), alo_softens_alerts(),
                  alo_get_line(ALO_LINE_NIGHTSTAND, line), alo_get_line(ALO_LINE_FIRST_LIGHT, line),
                  (int)mic_manager_get_owner());
  pbl_shell_print(sh, "code=%06u", (unsigned int)alo__get_code());
  return 0;
}

#ifdef CONFIG_SERVICE_ALO_TEST_RESET
static int prv_cmd_notes(const struct pbl_shell *sh, size_t argc, char **argv) {
  const uint32_t shown = alo_ui_notes_shown();

  pbl_shell_print(sh, "notes=%u note=%u", (unsigned int)(shown / 16U), (unsigned int)(shown % 16U));
  return 0;
}
PBL_SHELL_SUBCMD_ADD(sub_pebble, alo_notes, nullptr, "Show the last note", prv_cmd_notes, 0, 0);

static int prv_cmd_reset(const struct pbl_shell *sh, size_t argc, char **argv) {
  alo__test_reset();
  return 0;
}

//! The emulator has no gestures on its glass: tap2, or palm and the milliseconds it lies there.
static int prv_cmd_glass(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (strcmp(argv[1], "tap2") == 0) {
    touch_handle_gesture(TouchGesture_DoubleTap, 100, 100);
  } else if (argc > 2 && strcmp(argv[1], "palm") == 0) {
    touch_handle_gesture(TouchGesture_Palm, 100, 100);
    pbl_sleep_ms((uint32_t)strtoul(argv[2], nullptr, 10));
    touch_handle_gesture(TouchGesture_PalmRelease, 100, 100);
  } else {
    return -EINVAL;
  }
  return 0;
}

//! Nor does it have a wrist: x y z noise samples, or nothing to give it back its own.
static int prv_cmd_move(const struct pbl_shell *sh, size_t argc, char **argv) {
  static AccelRawData s_samples[25];
  int v[5] = {};

  if (argc < 6) {
    alo__test_play(nullptr, 0);
    return 0;
  }
  for (int i = 0; i < 5; i++) {
    v[i] = (int)strtol(argv[i + 1], nullptr, 10);
  }
  uint32_t seed = 1;
  while (v[4] > 0) {
    const uint32_t count = (uint32_t)PBL_MIN(v[4], 25);
    for (uint32_t i = 0; i < count; i++) {
      int16_t axes[3];
      for (int a = 0; a < 3; a++) {
        seed = (seed * 1103515245U) + 12345U;
        const int noise = (v[3] > 0) ? (int)((seed >> 16) % (2U * (uint32_t)v[3] + 1U)) - v[3] : 0;
        axes[a] = (int16_t)(v[a] + noise);
      }
      s_samples[i] = (AccelRawData){axes[0], axes[1], axes[2]};
    }
    alo__test_play(s_samples, count);
    v[4] -= (int)count;
  }
  return 0;
}

#ifdef CONFIG_SERVICE_ALO_LISTEN
static int prv_cmd_say(const struct pbl_shell *sh, size_t argc, char **argv) {
  alo__test_say((uint32_t)strtoul(argv[1], nullptr, 10));
  return 0;
}
PBL_SHELL_SUBCMD_ADD(sub_pebble, alo_say, nullptr, "Speak to the watch for some ms", prv_cmd_say, 2,
                     0);
#endif

//! An arm that goes up and down between two looks at the samples.
static int prv_cmd_batch(const struct pbl_shell *sh, size_t argc, char **argv) {
  static AccelRawData s_samples[100];

  for (int i = 0; i < 100; i++) {
    s_samples[i] = (i < 10)   ? (AccelRawData){100, -300, -950}
                   : (i < 40) ? (AccelRawData){100, -970, -150}
                              : (AccelRawData){980, -50, -100};
  }
  alo__test_play(s_samples, 100);
  return 0;
}

PBL_SHELL_SUBCMD_ADD(sub_pebble, alo_batch, nullptr, "Play a raise that is over", prv_cmd_batch, 0,
                     0);
PBL_SHELL_SUBCMD_ADD(sub_pebble, alo_glass, nullptr, "Play a gesture on the glass", prv_cmd_glass,
                     2, 1);
PBL_SHELL_SUBCMD_ADD(sub_pebble, alo_move, nullptr, "Play a motion of the wrist", prv_cmd_move, 1,
                     5);
PBL_SHELL_SUBCMD_ADD(sub_pebble, alo_reset, nullptr, "Forget everything alo", prv_cmd_reset, 0, 0);
#endif

PBL_SHELL_SUBCMD_ADD(sub_pebble, alo, nullptr, "Show the state of the alo link", prv_cmd_alo, 0, 0);
