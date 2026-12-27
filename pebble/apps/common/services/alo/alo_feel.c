/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! What the watch says without a word. How long and how hard a tick, a click and a thud drive the
//! motor is set for each board, see CONFIG_HAPTICS_TICK_US and the others.

#include <pebble/services/alo/alo.h>
#include <pebble/services/vibe_pattern.h>

#define GAP_MS 90
//! Of a click that is owed to whoever turned vibrations off.
#define MIN_CLICK_STRENGTH 40
#define SOFT_SCALE         40

static void prv_twice(VibeEffect effect) {
  (void)vibe_pattern_enqueue_effect(effect, 100);
  (void)vibe_pattern_enqueue_step(GAP_MS, false);
  (void)vibe_pattern_enqueue_effect(effect, 100);
}

bool alo_feel(enum alo_feel feel) {
  switch (feel) {
    case ALO_FEEL_RECORDING:
      // Whatever else is playing, and whatever the settings say: this one is not a matter of taste.
      return vibe_pattern_play_now(VibeEffect_Click, MIN_CLICK_STRENGTH);
    case ALO_FEEL_MARKED:
      (void)vibe_pattern_enqueue_effect(VibeEffect_Tick, 100);
      break;
    case ALO_FEEL_PAUSED:
      (void)vibe_pattern_enqueue_effect(VibeEffect_Thud, 100);
      break;
    case ALO_FEEL_UNDONE:
      prv_twice(VibeEffect_Tick);
      break;
    case ALO_FEEL_LEFT_PHONE:
      prv_twice(VibeEffect_Thud);
      break;
    case ALO_FEEL_SOFT:
      (void)vibe_pattern_enqueue_effect(VibeEffect_Tick, SOFT_SCALE);
      break;
    default:
      return false;
  }
  vibe_pattern_trigger_start();
  return true;
}
