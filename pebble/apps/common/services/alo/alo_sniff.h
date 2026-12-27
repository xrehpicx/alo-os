/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

//! When the watch listens while Ambient is on: a tenth of each second, a little longer when there
//! is something to hear, and all of it from the first speech until 20 seconds after the last. No
//! hardware in here.

#define ALO_SNIFF_FRAME_MS 20
#define ALO_SNIFF_FRAMES   5 //!< 100 ms.
//! In a row, for speech. The detector takes a click for four, as it holds on for a while.
#define ALO_SNIFF_LATCH 6
//! Most frames until a sniff ends one way or the other.
#define ALO_SNIFF_FRAMES_MAX (ALO_SNIFF_FRAMES + ALO_SNIFF_LATCH)
#define ALO_SNIFF_PERIOD_MS  1000
#define ALO_SNIFF_HOLD_MS    20000

//! Everything that has to be true for the watch to listen by itself. This is not the way a
//! recording starts: nobody touches anything here, so each of these is a condition of its own.
struct alo_listen_gate {
  bool session_v2;
  uint16_t phone_state; //!< ALO_PHONE_* as the phone last said, 0 when it did not.
  bool locked;
  bool ghost;
  bool worn;
  bool asleep;
  bool charging;
  bool off_the_record; //!< The wearer asked for a pause, confirmed by the phone or not.
  bool recording;      //!< A jot, which has the microphone.
};
bool alo_listen_is_allowed(const struct alo_listen_gate *gate);

enum alo_sniff_result {
  ALO_SNIFF_MORE,   //!< Leave the microphone on.
  ALO_SNIFF_CLOSE,  //!< Turn it off until the next second.
  ALO_SNIFF_SPEECH, //!< Speech began: leave it on, and send from this frame on.
  ALO_SNIFF_QUIET,  //!< Nobody spoke for a while: stop sending, and turn it off.
};

struct alo_sniff {
  bool speech;
  uint8_t frames;
  uint8_t run;
  uint16_t quiet;
};

//! Forgets everything, before the microphone is turned on.
void alo_sniff_begin(struct alo_sniff *s);
//! Follows a frame of 20 ms. @param spoiled The watch vibrated: the frame proves nothing.
enum alo_sniff_result alo_sniff_frame(struct alo_sniff *s, bool voiced, bool spoiled);
