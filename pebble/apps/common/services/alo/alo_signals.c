/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! What the system knows anyway and the alo app can use while Ambient is on: the song, how many
//! notifications were left alone, alarms, workouts and calls. It listens to the channels the system
//! has, and wakes nothing up. On Main, but for the counters.

#include "alo_crypto.h"
#include "alo_private.h"

#include <string.h>

#include <pbl/kernel/mutex.h>
#include <pbl/kernel/time.h>
#include <pbl/util/math.h>

#include <pebble/core/event_loop.h>
#include <pebble/services/activity/workout_service.h>
#include <pebble/services/alarms/alarm.h>
#include <pebble/services/music.h>
#include <pebble/services/notifications/notifications.h>

//! Rings further apart are different alarms, not snoozes.
#define ALARM_WINDOW_MS (90 * 60 * 1000)

static PBL_MUTEX_DEFINE(s_lock);
static struct {
  uint32_t song; //!< Hash of the last one that was told.
  // Undivided
  uint8_t speech; //!< enum alo_speech_source, as bits.
  uint64_t speech_ms;
  uint8_t left_alone;
  // Alarm
  uint8_t rings;
  uint64_t first_ring_ms;
  uint64_t last_ring_ms;
  bool alarm_over;
  // Workout
  bool workout;
  bool workout_paused;
  uint8_t workout_kind;
  uint64_t workout_since_ms;
  uint64_t workout_ms; //!< Before that, without the pauses.
} s_signals;

void alo_signals_wipe(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  alo_crypto_wipe(&s_signals, sizeof(s_signals));
  pbl_mutex_unlock(&s_lock);
}

// Song
////////////////////////////////////////////////////////////////////////////////////////////////////

static uint32_t prv_hash(uint32_t hash, const char *text) {
  do {
    hash = (hash ^ (uint8_t)*text) * 16777619U;
  } while (*text++ != '\0');
  return hash;
}

//! Cuts at a whole character.
static size_t prv_text_len(const char *text, size_t max) {
  size_t len = strnlen(text, MUSIC_BUFFER_LENGTH);

  if (len > max) {
    len = max;
    while (len > 0 && ((uint8_t)text[len] & 0xC0) == 0x80) {
      len--;
    }
  }
  return len;
}

static void prv_tell_song(void *unused) {
  char title[MUSIC_BUFFER_LENGTH] = "";
  char artist[MUSIC_BUFFER_LENGTH] = "";
  char album[MUSIC_BUFFER_LENGTH] = "";
  uint8_t tlv[ALO_CONTEXT_TLV_MAX];
  size_t len = 0;

  // Not even looked at otherwise.
  if (!alo__context_may_flow()) {
    return;
  }
  const uint8_t playing = (music_get_playback_state() == MusicPlayStatePlaying) ? 1 : 0;
  if (playing && music_has_now_playing()) {
    music_get_now_playing(title, artist, album);
  }
  const uint32_t song = prv_hash(prv_hash(prv_hash(2166136261U + playing, title), artist), album);

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  // Nothing to say either when no song was told and none plays.
  const bool news = song != s_signals.song && (playing || s_signals.song != 0);
  s_signals.song = playing ? song : 0;
  pbl_mutex_unlock(&s_lock);
  if (!news) {
    return;
  }
  len = alo_wire_put_tlv(tlv, sizeof(tlv), len, ALO_CONTEXT_PLAYING, &playing, 1);
  if (playing) {
    // All three have to fit in one frame, and the title matters most.
    const size_t room = alo_gatt_max_frame() - ALO_SEALED_OVERHEAD - 1 - 8 - 3 - (3 * 2);
    const size_t title_len = prv_text_len(title, PBL_MIN(ALO_CONTEXT_TEXT_MAX, room));
    const size_t artist_len = prv_text_len(artist, PBL_MIN(ALO_CONTEXT_TEXT_MAX, room - title_len));
    const size_t album_len =
        prv_text_len(album, PBL_MIN(ALO_CONTEXT_TEXT_MAX, room - title_len - artist_len));
    len = alo_wire_put_tlv(tlv, sizeof(tlv), len, ALO_CONTEXT_TITLE, title, title_len);
    len = alo_wire_put_tlv(tlv, sizeof(tlv), len, ALO_CONTEXT_ARTIST, artist, artist_len);
    len = alo_wire_put_tlv(tlv, sizeof(tlv), len, ALO_CONTEXT_ALBUM, album, album_len);
  }
  alo__add_context(tlv, len);
  alo_crypto_wipe(tlv, sizeof(tlv));
}

static void prv_music(void *data, void *context) {
  switch (music_event_type(data)) {
    case PebbleMediaEventTypeNowPlayingChanged:
    case PebbleMediaEventTypePlaybackStateChanged:
    case PebbleMediaEventTypeServerDisconnected:
      prv_tell_song(nullptr);
      break;
    default:
      break;
  }
}

void alo_signals_ambient_on(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_signals.song = 0;
  pbl_mutex_unlock(&s_lock);
  main_work_call(prv_tell_song, nullptr);
}

// Undivided
////////////////////////////////////////////////////////////////////////////////////////////////////

//! Only that something came or was answered. What it is, and from whom, is not asked for.
static void prv_notification(void *data, void *context) {
  const PebbleSysNotificationType type = notifications_get_event_type(data);

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_signals.speech != 0) {
    if (type == NotificationAdded && s_signals.left_alone < UINT8_MAX) {
      s_signals.left_alone++;
    } else if ((type == NotificationActedUpon || type == NotificationRemoved) &&
               s_signals.left_alone > 0) {
      s_signals.left_alone--;
    }
  }
  pbl_mutex_unlock(&s_lock);
}

void alo_signals_speech(enum alo_speech_source source, bool on) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool was = s_signals.speech != 0;
  s_signals.speech = (uint8_t)(on ? (s_signals.speech | source) : (s_signals.speech & ~source));
  const bool active = s_signals.speech != 0;
  const uint8_t count = s_signals.left_alone;
  const uint64_t since_ms = s_signals.speech_ms;
  if (active != was) {
    s_signals.speech_ms = pbl_uptime_ms();
    s_signals.left_alone = 0;
  }
  pbl_mutex_unlock(&s_lock);
  if (active || !was || count == 0) {
    return;
  }
  const uint16_t seconds =
      (uint16_t)PBL_MIN((pbl_uptime_ms() - since_ms) / 1000U, (uint64_t)UINT16_MAX);
  const uint8_t tlv[] = {
    ALO_CONTEXT_UNDIVIDED, 3, count, (uint8_t)seconds, (uint8_t)(seconds >> 8)
  };
  alo__add_context(tlv, sizeof(tlv));
}

// Alarms
////////////////////////////////////////////////////////////////////////////////////////////////////

static void prv_alarm(void *data, void *context) {
  const uint64_t now_ms = pbl_uptime_ms();

  // Whatever happens under a lock is not remembered for later.
  if (alo_is_locked() || alo_is_ghost()) {
    return;
  }
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_signals.rings == 0 || s_signals.alarm_over ||
      now_ms - s_signals.last_ring_ms > ALARM_WINDOW_MS) {
    s_signals.rings = 0;
    s_signals.alarm_over = false;
    s_signals.first_ring_ms = now_ms;
  }
  s_signals.rings += (s_signals.rings < UINT8_MAX) ? 1 : 0;
  s_signals.last_ring_ms = now_ms;
  pbl_mutex_unlock(&s_lock);
}

static void prv_alarm_updated(void *data, void *context) {
  // An alarm for once was turned off, and is gone. The next one to ring is another, not a snooze.
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_signals.alarm_over = true;
  pbl_mutex_unlock(&s_lock);
}

void alo_signals_up(void) {
  const uint64_t now_ms = pbl_uptime_ms();

  // The phone resumes only after the watch says so: it is tried again with the next step.
  if (!alo__context_may_flow()) {
    return;
  }
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const uint8_t rings = s_signals.rings;
  const uint64_t since_ms = now_ms - s_signals.first_ring_ms;
  const bool fresh = rings > 0 && now_ms - s_signals.last_ring_ms <= ALARM_WINDOW_MS;
  s_signals.rings = 0;
  pbl_mutex_unlock(&s_lock);
  if (!fresh) {
    return;
  }
  const uint16_t minutes = (uint16_t)PBL_MIN(since_ms / 60000U, (uint64_t)UINT16_MAX);
  const uint8_t tlv[] = {ALO_CONTEXT_ALARM, 3, rings, (uint8_t)minutes, (uint8_t)(minutes >> 8)};
  alo__add_context(tlv, sizeof(tlv));
}

// Workouts and calls
////////////////////////////////////////////////////////////////////////////////////////////////////

static uint8_t prv_workout_kind(void) {
  ActivitySessionType type;

  if (!workout_service_get_current_workout_type(&type)) {
    return ALO_WORKOUT_OPEN;
  }
  return (type == ActivitySessionType_Run)    ? ALO_WORKOUT_RUN
         : (type == ActivitySessionType_Walk) ? ALO_WORKOUT_WALK
                                              : ALO_WORKOUT_OPEN;
}

static void prv_workout(void *data, void *context) {
  const WorkoutEventType type = (WorkoutEventType)(uintptr_t)data;
  const uint64_t now_ms = pbl_uptime_ms();
  const uint8_t kind = prv_workout_kind();
  const bool paused = workout_service_is_paused();
  uint8_t what = 0;

  if (alo_is_locked() || alo_is_ghost()) {
    return;
  }
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (type == WorkoutEvent_Started) {
    what = ALO_WORKOUT_STARTED;
    s_signals.workout = true;
    s_signals.workout_paused = false;
    s_signals.workout_kind = kind;
    s_signals.workout_since_ms = now_ms;
    s_signals.workout_ms = 0;
  } else if (s_signals.workout && (type == WorkoutEvent_Paused || type == WorkoutEvent_Stopped)) {
    // One that began before a lock is not told of: it would say what happened under it.
    if (!s_signals.workout_paused) {
      s_signals.workout_ms += now_ms - s_signals.workout_since_ms;
    }
    s_signals.workout_since_ms = now_ms;
    if (type == WorkoutEvent_Stopped) {
      what = ALO_WORKOUT_ENDED;
      s_signals.workout = false;
    } else {
      what = paused ? ALO_WORKOUT_PAUSED : ALO_WORKOUT_RESUMED;
      s_signals.workout_paused = paused;
    }
  }
  // Neither steps, nor distance, nor heart rate: only for how long.
  const uint32_t seconds = (uint32_t)(s_signals.workout_ms / 1000U);
  const uint8_t told_kind = s_signals.workout_kind;
  pbl_mutex_unlock(&s_lock);
  if (what == 0) {
    return;
  }
  const uint8_t tlv[] = {
    ALO_CONTEXT_WORKOUT,
    6,
    what,
    told_kind,
    (uint8_t)seconds,
    (uint8_t)(seconds >> 8),
    (uint8_t)(seconds >> 16),
    (uint8_t)(seconds >> 24),
  };
  alo__add_context(tlv, sizeof(tlv));
}

void alo_note_call(enum alo_call what, enum alo_call_direction direction) {
  const uint8_t tlv[] = {ALO_CONTEXT_CALL, 2, (uint8_t)what, (uint8_t)direction};

  alo__add_context(tlv, sizeof(tlv));
}

void alo_signals_init(void) {
  static struct pbl_wire_subscriber s_subscribers[] = {
    {.chan = &music_chan, .fn = prv_music},
    {.chan = &notification_chan, .fn = prv_notification},
    {.chan = &alarm_chan, .fn = prv_alarm},
    {.chan = &alarm_updated_chan, .fn = prv_alarm_updated},
    {.chan = &workout_chan, .fn = prv_workout},
  };

  for (size_t i = 0; i < sizeof(s_subscribers) / sizeof(s_subscribers[0]); i++) {
    pbl_wire_subscribe(&s_subscribers[i]);
  }
}
