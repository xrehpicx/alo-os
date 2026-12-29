/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "alo_context.h"
#include "alo_sniff.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pebble/services/accel_manager_types.h>
#include <pebble/services/alo/alo.h>

// alo.c, for the GATT service. All on the Bluetooth host task.

enum alo_write_result {
  ALO_WRITE_OK,
  ALO_WRITE_MALFORMED,
  ALO_WRITE_NO_SESSION, //!< Sealed, but no session is open or the frame is not genuine.
  ALO_WRITE_NEEDS_BOND, //!< Pairing needs an encrypted link to a bonded phone.
};

//! @param bonded_link Whether the link is encrypted and with the bonded phone.
//! @param wait Whether to refuse a session for now, as the phone may be about to come back.
enum alo_write_result alo__handle_control(uint8_t *frame, size_t len, bool bonded_link, bool wait);
enum alo_write_result alo__handle_enso(uint8_t *frame, size_t len);
//! @param left_behind Whether it was the phone, and the connection faded away.
void alo__handle_disconnected(bool left_behind);
void alo__fill_info(struct alo_info *info);
//! With CONFIG_SERVICE_ALO_TEST_RESET only.
void alo__test_reset(void);
//! The code on the pairing prompt, 0 without one.
uint32_t alo__get_code(void);

//! Whether the bonded phone still has to be told that the watch has new services.
bool alo__services_are_news(void);
void alo__services_were_told(void);

//! Whether the light sensor can tell a room from a street. That of Pebble Round 2 is not calibrated
//! for indoor light.
#if defined(CONFIG_ALS) && defined(CONFIG_PLATFORM_EMERY)
#define ALO_KNOWS_LIGHT true
#else
#define ALO_KNOWS_LIGHT false
#endif

// alo.c, for what the watch notices by itself. On any task but the Bluetooth host's.

struct alo_presence {
  enum alo_body body;
  bool worn; //!< Shown by something: unknown is not worn.
  bool asleep;
  bool charging;
};
void alo__set_presence(const struct alo_presence *presence);
//! Keeps something for the phone, if it may flow right now. Dropped otherwise.
void alo__add_context(const uint8_t *tlv, size_t len);
bool alo__context_may_flow(void);
//! Starts a recording with an arm, without a touch: only for a raise that was just seen.
enum alo_error alo__record_start_raised(void);
//! Undoes the recording that runs, or that ended a moment ago. @return false without one.
bool alo__strike_jot(void);
//! Adds a minute to the ink of the day.
void alo__add_ink(uint32_t day, uint16_t minute, enum alo_body body, uint32_t lux);

// alo.c, for the listening.

void alo__get_listen_gate(struct alo_listen_gate *gate);
//! @return Number of the new stream.
uint16_t alo__ambient_started(struct alo_record_state *state);
void alo__ambient_ended(enum alo_record_reason reason);
//! Encrypts a packet into a frame of ALO_FRAME_MAX bytes. @return Its length, 0 if it may not be.
size_t alo__seal_audio(const uint8_t *packet, size_t len, uint8_t *frame);
void alo__status_changed(void);
//! Tells the app when the percentage is another one, so that it need not ask. On Main.
void alo__battery_changed(void);

// alo.c, for the audio.

//! Encrypts and sends an audio packet. @return 0, or -ENOMEM to try again later.
int alo__send_audio(const uint8_t *packet, size_t len);
//! The microphone was taken away.
void alo__audio_interrupted(void);

// alo_gatt.c

//! Sends a frame on Control or Audio. @return 0, -ENOMEM when there is no buffer for it now.
int alo_gatt_notify(enum alo_channel channel, const uint8_t *frame, size_t len);
//! Longest frame that the link takes now.
size_t alo_gatt_max_frame(void);
//! Keeps the link fast while audio flows.
void alo_gatt_set_fast(bool fast);

// alo_audio.c

bool alo_audio_start(uint16_t stream_id, struct alo_record_state *state);
//! @param flush Whether to send what is left, or to wipe it.
void alo_audio_stop(bool flush);
//! Sequence number of the next frame.
uint32_t alo_audio_next_seq(void);

// alo_listen.c

//! Something that alo_listen_is_allowed() looks at may have changed. From any task.
void alo_listen_update(void);
//! Turns the microphone off and forgets what was heard, before it returns.
void alo_listen_halt(enum alo_record_reason reason);
void alo_listen_on_screen(void);
enum alo_listening alo_listen_state(void);
//! Where the stream of speech is, for a mark. @return false without one.
bool alo_listen_position(uint16_t *stream_id, uint32_t *seq);

// alo_sense.c

void alo_sense_init(void);
//! Whether the watch is paired, or its phone was lost or found, may have changed. From any task.
void alo_sense_update(void);
void alo_sense_link(bool connected, bool left_behind);
//! A recording began or ended: an arm has to be followed closely.
void alo_sense_recording_changed(void);

//! With CONFIG_SERVICE_ALO_TEST_RESET only: feeds samples in place of the accelerometer's. Without
//! any, starts over with those of the accelerometer.
void alo__test_play(const AccelRawData *samples, uint32_t count);
//! With CONFIG_SERVICE_ALO_TEST_RESET only: speaks to the watch while it listens.
void alo__test_say(uint32_t ms);

// alo_signals.c

void alo_signals_init(void);
//! Forgets what it counted.
void alo_signals_wipe(void);
//! Who says that someone is speaking.
enum alo_speech_source {
  ALO_SPEECH_HEARD = 1 << 0,   //!< The watch hears it.
  ALO_SPEECH_MEETING = 1 << 1, //!< The phone is in a meeting.
};
void alo_signals_speech(enum alo_speech_source source, bool active);
void alo_signals_ambient_on(void);
//! The wearer got up.
void alo_signals_up(void);

// alo_touch.c

void alo_touch_init(void);
//! Marks the moment, if there is anything to mark, and lets the wearer feel it. On Main.
void alo__gesture_mark(enum alo_event_source source);
