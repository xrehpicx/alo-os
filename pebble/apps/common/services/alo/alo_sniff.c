/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include "alo_sniff.h"

#include <pebble/services/alo/alo_wire.h>

#define HOLD_FRAMES (ALO_SNIFF_HOLD_MS / ALO_SNIFF_FRAME_MS)

bool alo_listen_is_allowed(const struct alo_listen_gate *gate) {
  if (gate->locked || gate->ghost) {
    return false;
  }
  return gate->session_v2 && (gate->phone_state & ALO_PHONE_AMBIENT) != 0 &&
         (gate->phone_state & ALO_PHONE_WATCH_MIC) != 0 &&
         (gate->phone_state & ALO_PHONE_PAUSED) == 0 && gate->worn && !gate->asleep &&
         !gate->charging && !gate->off_the_record && !gate->recording;
}

void alo_sniff_begin(struct alo_sniff *s) {
  *s = (struct alo_sniff){};
}

enum alo_sniff_result alo_sniff_frame(struct alo_sniff *s, bool voiced, bool spoiled) {
  voiced = voiced && !spoiled;
  s->run = voiced ? (uint8_t)(s->run < UINT8_MAX ? s->run + 1 : s->run) : 0;

  if (!s->speech) {
    s->frames++;
    if (s->run >= ALO_SNIFF_LATCH) {
      s->speech = true;
      s->quiet = 0;
      return ALO_SNIFF_SPEECH;
    }
    // Something is there when the time is up: it stays to hear whether it goes on.
    return (s->frames >= ALO_SNIFF_FRAMES && s->run == 0) ? ALO_SNIFF_CLOSE : ALO_SNIFF_MORE;
  }

  if (s->run >= ALO_SNIFF_LATCH) {
    s->quiet = 0;
  } else if (++s->quiet >= HOLD_FRAMES) {
    s->speech = false;
    return ALO_SNIFF_QUIET;
  }
  return ALO_SNIFF_MORE;
}
