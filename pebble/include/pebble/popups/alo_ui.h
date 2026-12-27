/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>

//! The screens of the alo service. All on Main, and callable with main_work_call().

//! Shows the pairing prompt. @param code The six digits, cast to a pointer.
void alo_ui_show_pairing(void *code);
//! Drops the prompt. @param success Not null if the watch is now paired.
void alo_ui_pairing_ended(void *success);
//! Says once, after installing, how to connect.
void alo_ui_show_welcome(void *unused);
//! Short notes, over whatever is on the screen.
enum alo_note {
  ALO_NOTE_MARKED,
  ALO_NOTE_STRUCK,
  ALO_NOTE_PAUSING, //!< Asked for. Not said as done.
  ALO_NOTE_PAUSED,  //!< The phone said so.
  ALO_NOTE_NOT_PAUSED,
  ALO_NOTE_OPEN_ALO,
  ALO_NOTE_UPDATE_ALO,
  ALO_NOTE_LEFT_PHONE,
  ALO_NOTE_STOPPED,
};
void alo_ui_show_note(void *note);
//! With CONFIG_SERVICE_ALO_TEST_RESET only: how many were shown, times 16, plus the last one.
uint32_t alo_ui_notes_shown(void);

//! Shows or takes away the nightstand page. @param on Cast to a pointer.
void alo_ui_nightstand(void *on);
bool alo_ui_nightstand_is_on(void);
//! Shows the first light page, if there is a line for it.
void alo_ui_first_light(void *unused);
//! Has the recording bar or the listening dot drawn, or removed.
void alo_ui_recording_changed(void *unused);
