/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! The microphone of a recording: samples in, packets of Speex frames out.

#include "alo_crypto.h"
#include "alo_private.h"

#include <errno.h>
#include <string.h>

#include <pbl/kernel/malloc.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/time.h>
#include <pbl/logging/logging.h>

#include <pebble/services/mic_manager.h>
#include <pebble/services/voice/voice_speex.h>

PBL_LOG_MODULE_DECLARE(service_alo, CONFIG_SERVICE_ALO_LOG_LEVEL);

//! 60 ms per packet: what the phone hears is that much late, and the radio sends 17 a second.
#define FRAMES_PER_PACKET 3
#define MAX_FRAME_BYTES   70
//! Packets that find no buffer in a row before the recording gives up, about 5 s.
#define MAX_FAILURES 80

#define PACKET_SIZE (ALO_AUDIO_HEADER_LEN + (FRAMES_PER_PACKET * (1 + MAX_FRAME_BYTES)))
static_assert(PACKET_SIZE <= ALO_PLAIN_MAX, "An audio packet must fit in a frame");

//! One start or stop at a time. Not taken by the microphone's callback.
static PBL_MUTEX_DEFINE(s_control_lock);
//! Guards what follows. The microphone calls prv_samples() with its own locks held, so the
//! microphone is never started or stopped with this one held.
static PBL_MUTEX_DEFINE(s_lock);
static struct {
  bool running;
  uint16_t stream_id;
  int16_t *samples;
  size_t num_samples;
  uint32_t next_seq;
  uint32_t failures;
  uint8_t num_frames;
  size_t packet_len;
  uint8_t packet[PACKET_SIZE];
} s_audio;

//! s_lock is held.
static void prv_send_packet(void) {
  if (s_audio.num_frames == 0) {
    return;
  }
  alo_wire_put_audio_header(s_audio.packet, s_audio.stream_id,
                            s_audio.next_seq - s_audio.num_frames, s_audio.num_frames);
  // A packet that finds no buffer is dropped: the sequence numbers show the gap, and what follows
  // stays on time.
  s_audio.failures =
      (alo__send_audio(s_audio.packet, s_audio.packet_len) == 0) ? 0 : s_audio.failures + 1;
  s_audio.num_frames = 0;
  s_audio.packet_len = ALO_AUDIO_HEADER_LEN;
}

// On SysWorkq.
static void prv_samples(int16_t *samples, size_t count, void *context) {
  bool give_up = false;

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_audio.running && count == s_audio.num_samples) {
    uint8_t *frame = &s_audio.packet[s_audio.packet_len];
    const int len = voice_speex_encode_frame(samples, &frame[1], MAX_FRAME_BYTES);
    if (len > 0) {
      frame[0] = (uint8_t)len;
      s_audio.packet_len += 1U + (size_t)len;
      s_audio.num_frames++;
      s_audio.next_seq++;
      if (s_audio.num_frames == FRAMES_PER_PACKET) {
        prv_send_packet();
      }
    }
    give_up = (s_audio.failures == MAX_FAILURES);
  }
  pbl_mutex_unlock(&s_lock);
  if (give_up) {
    PBL_LOG_WRN("The phone does not take the audio");
    alo__audio_interrupted();
  }
}

static void prv_preempted(void *context) {
  alo__audio_interrupted();
}

static void prv_stop(bool flush);

static bool prv_start(uint16_t stream_id, struct alo_record_state *state) {
  AudioTransferInfoSpeex info;

  if (!voice_speex_init()) {
    return false;
  }
  voice_speex_get_transfer_info(&info);
  const size_t num_samples = (size_t)voice_speex_get_frame_size();
  int16_t *samples = pbl_malloc(num_samples * sizeof(int16_t));
  if (samples == nullptr) {
    voice_speex_deinit();
    return false;
  }

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_audio.running = true;
  s_audio.stream_id = stream_id;
  s_audio.samples = samples;
  s_audio.num_samples = num_samples;
  s_audio.next_seq = 0;
  s_audio.failures = 0;
  s_audio.num_frames = 0;
  s_audio.packet_len = ALO_AUDIO_HEADER_LEN;
  pbl_mutex_unlock(&s_lock);

  if (!mic_manager_acquire(MicClientAlo, prv_samples, nullptr, samples, num_samples, prv_preempted,
                           nullptr)) {
    prv_stop(false /* flush */);
    return false;
  }

  *state = (struct alo_record_state){
    .stream_id = stream_id,
    .recording = true,
    .sample_rate = MIC_MANAGER_SAMPLE_RATE,
    .frame_samples = (uint16_t)num_samples,
    .speex_bitstream = info.bitstream_version,
    .utc_ms = pbl_realtime_ms(),
    .mono_ms = pbl_uptime_ms(),
  };
  return true;
}

static void prv_stop(bool flush) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const bool was_running = s_audio.running;
  s_audio.running = false; // From here on, samples are dropped.
  int16_t *samples = s_audio.samples;
  const size_t num_samples = s_audio.num_samples;
  s_audio.samples = nullptr;
  if (was_running && flush) {
    prv_send_packet();
  }
  alo_crypto_wipe(s_audio.packet, sizeof(s_audio.packet));
  s_audio.num_frames = 0;
  s_audio.packet_len = ALO_AUDIO_HEADER_LEN;
  pbl_mutex_unlock(&s_lock);
  if (!was_running) {
    return;
  }

  mic_manager_release(MicClientAlo);
  voice_speex_deinit();
  alo_crypto_wipe(samples, num_samples * sizeof(int16_t));
  pbl_free(samples);
}

bool alo_audio_start(uint16_t stream_id, struct alo_record_state *state) {
  pbl_mutex_lock(&s_control_lock, PBL_FOREVER);
  const bool started = prv_start(stream_id, state);
  pbl_mutex_unlock(&s_control_lock);
  return started;
}

void alo_audio_stop(bool flush) {
  pbl_mutex_lock(&s_control_lock, PBL_FOREVER);
  prv_stop(flush);
  pbl_mutex_unlock(&s_control_lock);
}

uint32_t alo_audio_next_seq(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const uint32_t seq = s_audio.running ? s_audio.next_seq : 0;
  pbl_mutex_unlock(&s_lock);
  return seq;
}
