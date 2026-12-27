/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! The microphone while Ambient is on. It is off nine tenths of the time, comes on for good only
//! while someone speaks, and sends what it heard in bursts, so that the radio sleeps in between.
//!
//! This is not the way a recording starts: nobody touches the watch here. What allows it is all in
//! alo_listen_is_allowed(), which is asked before the microphone comes on and with each frame it
//! gives, and it is only asked once a frame with the dot is on the screen.

#include "alo_burst.h"
#include "alo_crypto.h"
#include "alo_guard.h"
#include "alo_private.h"

#include <errno.h>
#include <stdatomic.h>
#include <string.h>

#include <pbl/kernel/malloc.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>

#include <fvad.h>
#include <pebble/core/event_loop.h>
#include <pebble/popups/alo_ui.h>
#include <pebble/services/mic_manager.h>
#include <pebble/services/vibe_pattern.h>
#include <pebble/services/voice/voice_speex.h>

PBL_LOG_MODULE_DECLARE(service_alo, CONFIG_SERVICE_ALO_LOG_LEVEL);

#ifdef CONFIG_SERVICE_ALO_LISTEN

#define FRAME_SAMPLES  ((MIC_MANAGER_SAMPLE_RATE / 1000) * ALO_SNIFF_FRAME_MS)
#define BURST_RETRY_MS 40
#define DOT_TIMEOUT_MS 3000
#define RETRY_MS       5000
//! The one that least takes noise for speech.
#define VAD_MODE 3

enum listen_phase {
  LISTEN_OFF,
  LISTEN_WAIT_DOT, //!< The microphone stays off until the dot is on screen.
  LISTEN_PAUSED,   //!< Between two sniffs.
  LISTEN_SNIFF,
  LISTEN_SPEECH,
};

struct listen_buffers {
  int16_t samples[FRAME_SAMPLES];
  //! The sniff that found the speech has its first words.
  int16_t sniffed[ALO_SNIFF_FRAMES_MAX][FRAME_SAMPLES];
  uint8_t num_sniffed;
  //! In memory only, and never written to flash.
  struct alo_burst burst;
};

//! One start or stop at a time. Not taken by the microphone's callback.
static PBL_MUTEX_DEFINE(s_control_lock);
//! Guards what follows. The microphone is never turned on or off with this one held.
static PBL_MUTEX_DEFINE(s_lock);
static struct {
  enum listen_phase phase;
  bool encoder;
  bool ending; //!< The speech is over, and the rest of it is on its way.
  bool preempted;
  struct Fvad *vad;
  struct alo_sniff sniff;
  struct listen_buffers *buffers;
  uint16_t stream_id;
  uint8_t frame[ALO_FRAME_MAX]; //!< Encrypted already, but the radio had no room.
  size_t frame_len;
  bool fast; //!< The link was asked to hurry.
} s_listen;
static atomic_bool s_dot;
//! enum alo_listening. Read with the lock of alo.c held, which is taken inside of s_lock.
static atomic_int s_state;
//! The click for this stretch of Ambient was felt.
static bool s_felt;

static void prv_sniff_work(struct pbl_work *work);
static void prv_flush_work(struct pbl_work *work);
static void prv_dot_timeout(struct pbl_work *work);
static PBL_DELAYED_WORK_DEFINE(s_sniff_work, prv_sniff_work);
static PBL_DELAYED_WORK_DEFINE(s_flush_work, prv_flush_work);
static PBL_DELAYED_WORK_DEFINE(s_dot_work, prv_dot_timeout);
// Asked for with each frame or change of anything: asked for twice, they run once, and never wait
// for room in the queue.
static void prv_update(struct pbl_work *work);
static void prv_close(struct pbl_work *work);
static void prv_forbidden(struct pbl_work *work);
static void prv_dot_shown(struct pbl_work *work);
static void prv_redraw(struct pbl_work *work);
static PBL_WORK_DEFINE(s_update_work, prv_update);
static PBL_WORK_DEFINE(s_close_work, prv_close);
static PBL_WORK_DEFINE(s_forbidden_work, prv_forbidden);
static PBL_WORK_DEFINE(s_shown_work, prv_dot_shown);
static PBL_WORK_DEFINE(s_redraw_work, prv_redraw);

//! s_lock is held.
static void prv_set_phase(enum listen_phase phase) {
  s_listen.phase = phase;
  atomic_store(&s_state, (phase == LISTEN_SPEECH)                            ? ALO_LISTENING_SPEECH
                         : (phase == LISTEN_PAUSED || phase == LISTEN_SNIFF) ? ALO_LISTENING_SNIFF
                                                                             : ALO_LISTENING_OFF);
}

static bool prv_is_allowed(void) {
  struct alo_listen_gate gate;

  if (alo_is_locked()) {
    return false;
  }
  alo__get_listen_gate(&gate);
  return alo_listen_is_allowed(&gate);
}

static void prv_redraw(struct pbl_work *work) {
  main_work_call(alo_ui_recording_changed, nullptr);
}

static void prv_show_dot(bool on) {
  if (atomic_exchange(&s_dot, on) != on) {
    main_work_call(alo_ui_recording_changed, nullptr);
  }
}

// -------------------------------------------------------------------------------------------------
// Sending, on SysWorkq

//! Encrypts the next packet, if there is none already. s_lock is held.
static void prv_next_packet(void) {
  uint8_t packet[ALO_PLAIN_MAX];
  const size_t len = alo_burst_take(&s_listen.buffers->burst, s_listen.stream_id, packet,
                                    alo_gatt_max_frame() - ALO_SEALED_OVERHEAD);

  if (len > 0) {
    s_listen.frame_len = alo__seal_audio(packet, len, s_listen.frame);
    alo_crypto_wipe(packet, sizeof(packet));
  }
}

static void prv_flush_work(struct pbl_work *work) {
  bool again = false;
  bool ended = false;
  enum alo_record_reason reason = ALO_RECORD_REASON_QUIET;

  if (!prv_is_allowed()) {
    alo_listen_halt(ALO_RECORD_REASON_DISARMED);
    return;
  }
  bool fast = false;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool was_fast = s_listen.fast;
  while (s_listen.buffers != nullptr) {
    if (s_listen.frame_len == 0) {
      prv_next_packet();
    }
    if (s_listen.frame_len == 0) {
      break;
    }
    if (alo_gatt_notify(ALO_CHANNEL_AUDIO, s_listen.frame, s_listen.frame_len) == -ENOMEM) {
      again = true;
      break;
    }
    s_listen.frame_len = 0;
  }
  if (!again && s_listen.ending) {
    s_listen.ending = false;
    ended = true;
    reason = s_listen.preempted ? ALO_RECORD_REASON_INTERRUPTED : ALO_RECORD_REASON_QUIET;
  }
  // The slow link of a watch that sleeps takes a burst well enough. To change its pace each time
  // would cost more than it saves.
  fast = again && (was_fast || s_listen.buffers->burst.used >= ALO_BURST_URGENT);
  s_listen.fast = fast;
  pbl_mutex_unlock(&s_lock);
  if (fast != was_fast) {
    alo_gatt_set_fast(fast);
  }
  if (again) {
    pbl_delayed_work_reschedule(&pbl_sys_workq, &s_flush_work, PBL_MSEC(BURST_RETRY_MS));
    return;
  }
  if (ended) {
    alo__ambient_ended(reason);
  }
}

// -------------------------------------------------------------------------------------------------
// Hearing, on SysWorkq

//! s_lock is held. Changes the samples.
static void prv_encode(int16_t *samples) {
  uint8_t data[ALO_BURST_MAX_LEN];
  const int len = voice_speex_encode_frame(samples, data, sizeof(data));

  alo_burst_put(&s_listen.buffers->burst, data, (len > 0) ? (size_t)len : 0);
}

//! The first words are in the sniff. s_lock is held.
static bool prv_begin_speech(struct alo_record_state *state) {
  AudioTransferInfoSpeex info;

  if (s_listen.ending || !voice_speex_init()) {
    return false; // What was said before is still on its way.
  }
  s_listen.encoder = true;
  s_listen.preempted = false;
  alo_burst_begin(&s_listen.buffers->burst);
  voice_speex_get_transfer_info(&info);
  const uint32_t ago_ms = s_listen.buffers->num_sniffed * ALO_SNIFF_FRAME_MS;
  *state = (struct alo_record_state){
    .recording = true,
    .sample_rate = MIC_MANAGER_SAMPLE_RATE,
    .frame_samples = FRAME_SAMPLES,
    .speex_bitstream = info.bitstream_version,
    .utc_ms = pbl_realtime_ms() - ago_ms,
    .mono_ms = pbl_uptime_ms() - ago_ms,
  };
  prv_set_phase(LISTEN_SPEECH);
  s_listen.stream_id = alo__ambient_started(state);
  for (uint8_t i = 0; i < s_listen.buffers->num_sniffed; i++) {
    prv_encode(s_listen.buffers->sniffed[i]);
  }
  alo_crypto_wipe(s_listen.buffers->sniffed, sizeof(s_listen.buffers->sniffed));
  s_listen.buffers->num_sniffed = 0;
  return true;
}

//! Turns the microphone off until the next sniff.
static void prv_close(struct pbl_work *work) {
  bool flush = false;

  pbl_mutex_lock(&s_control_lock, PBL_FOREVER);
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool open = s_listen.phase == LISTEN_SNIFF || s_listen.phase == LISTEN_SPEECH;
  const bool encoder = s_listen.encoder;
  if (open) {
    flush = s_listen.phase == LISTEN_SPEECH;
    s_listen.ending = flush;
    prv_set_phase(LISTEN_PAUSED);
    s_listen.encoder = false;
    alo_crypto_wipe(s_listen.buffers->sniffed, sizeof(s_listen.buffers->sniffed));
    s_listen.buffers->num_sniffed = 0;
  }
  pbl_mutex_unlock(&s_lock);
  if (open) {
    mic_manager_release(MicClientAloAmbient);
    if (encoder) {
      voice_speex_deinit();
    }
    pbl_delayed_work_reschedule(
        &pbl_sys_workq, &s_sniff_work,
        PBL_MSEC(ALO_SNIFF_PERIOD_MS - (ALO_SNIFF_FRAMES * ALO_SNIFF_FRAME_MS)));
  }
  pbl_mutex_unlock(&s_control_lock);
  if (flush) {
    pbl_delayed_work_reschedule(&pbl_sys_workq, &s_flush_work, PBL_MSEC(0));
    main_work_call(alo_ui_recording_changed, nullptr);
  }
}

static void prv_forbidden(struct pbl_work *work) {
  alo_listen_halt(ALO_RECORD_REASON_DISARMED);
  alo_listen_update();
}

#ifdef CONFIG_SERVICE_ALO_TEST_RESET
static atomic_uint s_test_voice_until_ms; //!< The lower half of the uptime is enough.

void alo__test_say(uint32_t ms) {
  atomic_store(&s_test_voice_until_ms, (uint32_t)pbl_uptime_ms() + ms);
}

//! The emulator has no voice: a tone, which the detector takes for one.
static void prv_test_voice(int16_t *samples, size_t count) {
  if ((uint32_t)pbl_uptime_ms() < atomic_load(&s_test_voice_until_ms)) {
    for (size_t i = 0; i < count; i++) {
      samples[i] = (i % 40 < 20) ? 8000 : -8000;
    }
  }
}
#endif

static void prv_samples(int16_t *samples, size_t count, void *context) {
  struct alo_record_state state;
  bool close = false;
  bool began = false;

  // With each frame: whatever changed since the last one counts for this one.
  if (alo_is_locked() || !prv_is_allowed()) {
    alo_crypto_wipe(samples, count * sizeof(int16_t));
    (void)pbl_work_submit(&pbl_sys_workq, &s_forbidden_work);
    return;
  }
#ifdef CONFIG_SERVICE_ALO_TEST_RESET
  prv_test_voice(samples, count);
#endif
  // The motor is louder than any voice.
  const bool spoiled =
      alo_haptics_spoil(vibes_get_vibe_strength(), vibes_get_time_since_last_vibe_ms());

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if ((s_listen.phase == LISTEN_SNIFF || s_listen.phase == LISTEN_SPEECH) &&
      count == FRAME_SAMPLES) {
    struct listen_buffers *b = s_listen.buffers;
    const bool voiced = fvad_process(s_listen.vad, samples, count) == 1;
    const enum alo_sniff_result result = alo_sniff_frame(&s_listen.sniff, voiced, spoiled);

    if (s_listen.phase == LISTEN_SPEECH) {
      prv_encode(samples);
      close = (result == ALO_SNIFF_QUIET);
      if (b->burst.used >= ALO_BURST_FLUSH && !pbl_delayed_work_is_pending(&s_flush_work)) {
        pbl_delayed_work_reschedule(&pbl_sys_workq, &s_flush_work, PBL_MSEC(0));
      }
    } else {
      if (b->num_sniffed < ALO_SNIFF_FRAMES_MAX) {
        memcpy(b->sniffed[b->num_sniffed++], samples, sizeof(b->sniffed[0]));
      }
      if (result == ALO_SNIFF_SPEECH) {
        began = prv_begin_speech(&state);
        close = !began;
      } else {
        close = (result == ALO_SNIFF_CLOSE);
      }
    }
  }
  pbl_mutex_unlock(&s_lock);
  if (began) {
    (void)pbl_work_submit(&pbl_sys_workq,
                          &s_redraw_work); // The dot fills. Main may be waiting for this.
  }
  if (close) {
    (void)pbl_work_submit(&pbl_sys_workq, &s_close_work);
  }
}

static void prv_preempted(void *context) {
  // A recording, a call, dictation or an app has it now. The next sniff finds out when it is over.
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_listen.preempted = true;
  pbl_mutex_unlock(&s_lock);
  (void)pbl_work_submit(&pbl_sys_workq, &s_close_work);
}

static void prv_sniff_work(struct pbl_work *work) {
  if (!prv_is_allowed()) {
    alo_listen_halt(ALO_RECORD_REASON_DISARMED);
    return;
  }
  pbl_mutex_lock(&s_control_lock, PBL_FOREVER);
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool wanted = (s_listen.phase == LISTEN_PAUSED);
  if (wanted) {
    prv_set_phase(LISTEN_SNIFF);
    s_listen.buffers->num_sniffed = 0;
    alo_sniff_begin(&s_listen.sniff);
  }
  int16_t *samples = wanted ? s_listen.buffers->samples : nullptr;
  pbl_mutex_unlock(&s_lock);

  if (wanted && !mic_manager_acquire(MicClientAloAmbient, prv_samples, nullptr, samples,
                                     FRAME_SAMPLES, prv_preempted, nullptr)) {
    pbl_mutex_lock(&s_lock, PBL_FOREVER);
    prv_set_phase(LISTEN_PAUSED);
    pbl_mutex_unlock(&s_lock);
    pbl_delayed_work_reschedule(&pbl_sys_workq, &s_sniff_work, PBL_MSEC(ALO_SNIFF_PERIOD_MS));
  }
  pbl_mutex_unlock(&s_control_lock);
}

// -------------------------------------------------------------------------------------------------
// On and off

void alo_listen_halt(enum alo_record_reason reason) {
  pbl_mutex_lock(&s_control_lock, PBL_FOREVER);
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const enum listen_phase phase = s_listen.phase;
  const bool sending = phase == LISTEN_SPEECH || s_listen.ending;
  const bool encoder = s_listen.encoder;
  struct listen_buffers *buffers = s_listen.buffers;
  struct Fvad *vad = s_listen.vad;
  prv_set_phase(LISTEN_OFF); // From here on, samples are dropped.
  s_listen.ending = false;
  s_listen.encoder = false;
  s_listen.buffers = nullptr;
  s_listen.vad = nullptr;
  s_listen.frame_len = 0;
  const bool fast = s_listen.fast;
  s_listen.fast = false;
  alo_crypto_wipe(s_listen.frame, sizeof(s_listen.frame));
  pbl_mutex_unlock(&s_lock);

  if (phase != LISTEN_OFF) {
    pbl_delayed_work_cancel(&s_sniff_work);
    pbl_delayed_work_cancel(&s_flush_work);
    pbl_delayed_work_cancel(&s_dot_work);
    if (phase == LISTEN_SNIFF || phase == LISTEN_SPEECH) {
      mic_manager_release(MicClientAloAmbient);
    }
    if (encoder) {
      voice_speex_deinit();
    }
    // The microphone wrote into them until just now.
    alo_crypto_wipe(buffers, sizeof(*buffers));
    pbl_free(buffers);
    fvad_free(vad);
    if (fast) {
      alo_gatt_set_fast(false);
    }
  }
  pbl_mutex_unlock(&s_control_lock);
  if (phase == LISTEN_OFF) {
    return;
  }
  // Only now: the dot outlasts the microphone.
  prv_show_dot(false);
  if (sending) {
    // What was not sent yet is not sent any more.
    alo__ambient_ended(reason);
  } else {
    alo__status_changed();
  }
}

static bool prv_arm(void) {
  struct listen_buffers *buffers = pbl_zalloc(sizeof(*buffers));
  struct Fvad *vad = fvad_new();
  bool armed = false;

  if (buffers == nullptr || vad == nullptr || fvad_set_mode(vad, VAD_MODE) != 0 ||
      fvad_set_sample_rate(vad, MIC_MANAGER_SAMPLE_RATE) != 0) {
    PBL_LOG_WRN("No memory to listen");
  } else {
    pbl_mutex_lock(&s_lock, PBL_FOREVER);
    if (s_listen.phase == LISTEN_OFF) {
      prv_set_phase(LISTEN_WAIT_DOT);
      s_listen.buffers = buffers;
      s_listen.vad = vad;
      armed = true;
    }
    pbl_mutex_unlock(&s_lock);
  }
  if (!armed) {
    pbl_free(buffers);
    if (vad != nullptr) {
      fvad_free(vad);
    }
  }
  return armed;
}

static void prv_update(struct pbl_work *work) {
  struct alo_listen_gate gate;

  alo__get_listen_gate(&gate);
  if ((gate.phone_state & (ALO_PHONE_AMBIENT | ALO_PHONE_WATCH_MIC)) !=
          (ALO_PHONE_AMBIENT | ALO_PHONE_WATCH_MIC) ||
      (gate.phone_state & ALO_PHONE_PAUSED) != 0 || gate.locked || gate.ghost) {
    s_felt = false; // The next time is a new one.
  }
  if (!alo_listen_is_allowed(&gate)) {
    alo_listen_halt(ALO_RECORD_REASON_DISARMED);
    return;
  }
  pbl_mutex_lock(&s_control_lock, PBL_FOREVER);
  const bool off = alo_listen_state() == ALO_LISTENING_OFF && !alo_is_listening();
  const bool armed = off && prv_arm();
  pbl_mutex_unlock(&s_control_lock);
  if (armed) {
    prv_show_dot(true);
    pbl_delayed_work_reschedule(&pbl_sys_workq, &s_dot_work, PBL_MSEC(DOT_TIMEOUT_MS));
  } else if (off) {
    pbl_delayed_work_reschedule(&pbl_sys_workq, &s_dot_work, PBL_MSEC(RETRY_MS));
  }
}

void alo_listen_update(void) {
  (void)pbl_work_submit(&pbl_sys_workq, &s_update_work);
}

static void prv_dot_shown(struct pbl_work *work) {
  // Felt too, but only when Ambient begins, not after each recording in between.
  if (!prv_is_allowed() || (!s_felt && !alo_feel(ALO_FEEL_RECORDING))) {
    alo_listen_halt(ALO_RECORD_REASON_DISARMED);
    return;
  }
  s_felt = true;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool begin = (s_listen.phase == LISTEN_WAIT_DOT);
  if (begin) {
    prv_set_phase(LISTEN_PAUSED);
  }
  pbl_mutex_unlock(&s_lock);
  if (begin) {
    pbl_delayed_work_cancel(&s_dot_work);
    // Not before the click is over.
    pbl_delayed_work_reschedule(&pbl_sys_workq, &s_sniff_work, PBL_MSEC(ALO_SNIFF_PERIOD_MS));
    alo__status_changed();
  }
}

void alo_listen_on_screen(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool waiting = (s_listen.phase == LISTEN_WAIT_DOT);
  pbl_mutex_unlock(&s_lock);
  if (waiting) {
    (void)pbl_work_submit(&pbl_sys_workq, &s_shown_work);
  }
}

static void prv_dot_timeout(struct pbl_work *work) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool waiting = (s_listen.phase == LISTEN_WAIT_DOT);
  pbl_mutex_unlock(&s_lock);
  if (waiting) {
    PBL_LOG_WRN("The dot did not get on screen: not listening");
    alo_listen_halt(ALO_RECORD_REASON_DISARMED);
  }
  prv_update(nullptr);
}

bool alo_is_listening(void) {
  return atomic_load(&s_dot);
}

enum alo_listening alo_listen_state(void) {
  return (enum alo_listening)atomic_load(&s_state);
}

bool alo_listen_position(uint16_t *stream_id, uint32_t *seq) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool speech = (s_listen.phase == LISTEN_SPEECH);
  if (speech) {
    *stream_id = s_listen.stream_id;
    *seq = s_listen.buffers->burst.next_seq;
  }
  pbl_mutex_unlock(&s_lock);
  return speech;
}

#else // CONFIG_SERVICE_ALO_LISTEN

void alo_listen_halt(enum alo_record_reason reason) {
}

void alo_listen_update(void) {
}

void alo_listen_on_screen(void) {
}

bool alo_is_listening(void) {
  return false;
}

enum alo_listening alo_listen_state(void) {
  return ALO_LISTENING_OFF;
}

bool alo_listen_position(uint16_t *stream_id, uint32_t *seq) {
  return false;
}

#endif // CONFIG_SERVICE_ALO_LISTEN
