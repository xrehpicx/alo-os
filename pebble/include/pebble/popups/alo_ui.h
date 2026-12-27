/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

//! The screens of the alo service. All on Main, and callable with main_work_call().

//! Shows the pairing prompt. @param code The six digits, cast to a pointer.
void alo_ui_show_pairing(void *code);
//! Drops the prompt. @param success Not null if the watch is now paired.
void alo_ui_pairing_ended(void *success);
//! Says once, after installing, how to connect.
void alo_ui_show_welcome(void *unused);
//! Has the recording bar drawn, or removed.
void alo_ui_recording_changed(void *unused);
