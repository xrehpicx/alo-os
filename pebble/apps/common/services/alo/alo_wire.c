/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <pebble/services/alo/alo_wire.h>

static uint8_t *prv_put_u16(uint8_t *p, uint16_t v) {
  *p++ = (uint8_t)v;
  *p++ = (uint8_t)(v >> 8);
  return p;
}

static uint8_t *prv_put_u32(uint8_t *p, uint32_t v) {
  p = prv_put_u16(p, (uint16_t)v);
  return prv_put_u16(p, (uint16_t)(v >> 16));
}

static uint8_t *prv_put_u64(uint8_t *p, uint64_t v) {
  p = prv_put_u32(p, (uint32_t)v);
  return prv_put_u32(p, (uint32_t)(v >> 32));
}

void alo_wire_nonce(uint8_t nonce[ALO_GCM_NONCE_LEN], enum alo_direction dir,
                    enum alo_channel channel, uint32_t counter) {
  memset(nonce, 0, ALO_GCM_NONCE_LEN);
  nonce[0] = (uint8_t)dir;
  nonce[1] = (uint8_t)channel;
  prv_put_u32(&nonce[8], counter);
}

size_t alo_wire_put_clear(uint8_t *frame, size_t size, uint8_t version, uint8_t opcode,
                          const void *payload, size_t len) {
  if (size < ALO_CLEAR_HEADER_LEN || len > size - ALO_CLEAR_HEADER_LEN) {
    return 0;
  }
  frame[0] = version;
  frame[1] = ALO_FRAME_CLEAR;
  frame[2] = opcode;
  if (len > 0) {
    memcpy(&frame[ALO_CLEAR_HEADER_LEN], payload, len);
  }
  return ALO_CLEAR_HEADER_LEN + len;
}

bool alo_wire_get_clear(const uint8_t *frame, size_t len, uint8_t *version, uint8_t *opcode,
                        const uint8_t **payload, size_t *payload_len) {
  if (len < ALO_CLEAR_HEADER_LEN || len > ALO_FRAME_MAX || frame[0] < ALO_PROTO_OLDEST ||
      frame[0] > ALO_PROTO_NEWEST || frame[1] != ALO_FRAME_CLEAR) {
    return false;
  }
  *version = frame[0];
  *opcode = frame[2];
  *payload = &frame[ALO_CLEAR_HEADER_LEN];
  *payload_len = len - ALO_CLEAR_HEADER_LEN;
  return true;
}

void alo_wire_put_sealed_header(uint8_t frame[ALO_SEALED_HEADER_LEN], uint8_t version,
                                uint32_t counter) {
  frame[0] = version;
  frame[1] = ALO_FRAME_SEALED;
  prv_put_u32(&frame[2], counter);
}

bool alo_wire_get_sealed_header(const uint8_t *frame, size_t len, uint8_t version,
                                uint32_t *counter) {
  if (len <= ALO_SEALED_OVERHEAD || len > ALO_FRAME_MAX || frame[0] != version ||
      frame[1] != ALO_FRAME_SEALED) {
    return false;
  }
  *counter = alo_get_u32(&frame[2]);
  return true;
}

size_t alo_wire_put_status(uint8_t out[ALO_STATUS_LEN], uint8_t version,
                           const struct alo_status *status) {
  uint8_t *p = prv_put_u16(out, status->flags);
  *p++ = status->battery_percent;
  *p++ = status->pending_events;
  p = prv_put_u32(p, status->lock_epoch);
  p = prv_put_u16(p, status->stream_id);
  p = prv_put_u64(p, status->utc_ms);
  p = prv_put_u64(p, status->mono_ms);
  if (version >= ALO_PROTO_V2) {
    *p++ = (uint8_t)alo_wire_body((enum alo_body)status->body);
    *p++ = status->listening;
    p = prv_put_u16(p, 0);
  }
  return (size_t)(p - out);
}

size_t alo_wire_put_record_state(uint8_t out[ALO_RECORD_STATE_LEN], uint8_t version,
                                 const struct alo_record_state *state) {
  uint8_t *p = prv_put_u16(out, state->stream_id);
  *p++ = state->recording ? 1 : 0;
  // Version 1 has no word for a jot that was struck. The strike itself, an event, follows.
  *p++ = (version < ALO_PROTO_V2 && state->reason > ALO_RECORD_REASON_INTERRUPTED)
             ? ALO_RECORD_REASON_USER
             : state->reason;
  *p++ = ALO_CODEC_SPEEX_WB;
  *p++ = state->speex_bitstream;
  p = prv_put_u16(p, state->sample_rate);
  p = prv_put_u16(p, state->frame_samples);
  p = prv_put_u64(p, state->utc_ms);
  p = prv_put_u64(p, state->mono_ms);
  if (version >= ALO_PROTO_V2) {
    *p++ = state->kind;
    *p++ = state->source;
  }
  return (size_t)(p - out);
}

uint8_t alo_wire_source_v1(uint8_t source) {
  switch (source) {
    case ALO_SOURCE_BUTTON:
    case ALO_SOURCE_TOUCH:
    case ALO_SOURCE_DOUBLE_TAP:
      return source;
    case ALO_SOURCE_KNOCK:
      return ALO_SOURCE_DOUBLE_TAP;
    default:
      return ALO_SOURCE_TOUCH;
  }
}

size_t alo_wire_put_event(uint8_t out[ALO_EVENT_MAX_LEN], uint8_t version,
                          const struct alo_event *event) {
  uint8_t *p = prv_put_u32(out, event->id);
  p = prv_put_u64(p, event->utc_ms);
  p = prv_put_u64(p, event->mono_ms);
  *p++ = (version >= ALO_PROTO_V2) ? event->source : alo_wire_source_v1(event->source);
  *p++ = event->flags;
  switch (event->opcode) {
    case ALO_OP_MARK:
      p = prv_put_u16(p, event->stream_id);
      p = prv_put_u32(p, event->audio_seq);
      break;
    case ALO_OP_STRIKE_THAT:
      p = prv_put_u16(p, event->window_s);
      break;
    case ALO_OP_THE_ASK_STOP:
      break;
    default:
      return 0;
  }
  return (size_t)(p - out);
}

void alo_wire_put_audio_header(uint8_t out[ALO_AUDIO_HEADER_LEN], uint16_t stream_id, uint32_t seq,
                               uint8_t count) {
  uint8_t *p = prv_put_u16(out, stream_id);
  p = prv_put_u32(p, seq);
  *p = count;
}

size_t alo_wire_put_result(uint8_t out[ALO_RESULT_LEN], uint8_t opcode, enum alo_result result,
                           uint32_t counter) {
  out[0] = opcode;
  out[1] = (uint8_t)result;
  prv_put_u32(&out[2], counter);
  return ALO_RESULT_LEN;
}

size_t alo_wire_put_info(uint8_t out[ALO_INFO_LEN], const struct alo_info *info) {
  uint8_t *p = out;
  // A client of version 1 gives up on anything but its own here, so the newest version is told in
  // what was a reserved byte.
  *p++ = ALO_PROTO_OLDEST;
  *p++ = info->board;
  *p++ = info->hw_platform;
  *p++ = info->state;
  p = prv_put_u32(p, info->features);
  memcpy(p, info->os_version, sizeof(info->os_version));
  p += sizeof(info->os_version);
  *p++ = ALO_PROTO_NEWEST;
  memset(p, 0, sizeof(info->fw_version));
  strncpy((char *)p, info->fw_version, sizeof(info->fw_version) - 1);
  p += sizeof(info->fw_version);
  return (size_t)(p - out);
}

bool alo_wire_get_haptic(const uint8_t *data, size_t len, uint8_t version,
                         struct alo_haptic *haptic) {
  uint32_t total_ms = 0;

  if (len < 2 || data[0] > ((version >= ALO_PROTO_V2) ? 1 : 0)) {
    return false;
  }
  haptic->urgent = (data[0] == 1);
  const uint8_t count = data[1];
  if (count == 0 || count > ALO_HAPTIC_MAX_SEGMENTS || len != 2U + (2U * count)) {
    return false;
  }
  haptic->count = count;
  for (uint8_t i = 0; i < count; i++) {
    const uint16_t ms = alo_get_u16(&data[2 + (2 * i)]);
    if (ms == 0 || ms > ALO_HAPTIC_MAX_SEGMENT_MS) {
      return false;
    }
    haptic->segments_ms[i] = ms;
    total_ms += ms;
  }
  return total_ms <= ALO_HAPTIC_MAX_TOTAL_MS;
}

bool alo_wire_get_enso(const uint8_t *data, size_t len, struct alo_enso *enso) {
  if (len != ALO_ENSO_LEN || data[0] != ALO_ENSO_FORMAT || data[1] >= ALO_ENSO_STYLES) {
    return false;
  }
  // Reserved bytes must be zero, so that a later format cannot be taken for this one.
  if (data[3] != 0 || data[10] != 0 || data[11] != 0) {
    return false;
  }
  const uint16_t ttl_min = alo_get_u16(&data[8]);
  if (ttl_min == 0 || ttl_min > ALO_ENSO_MAX_TTL_MIN) {
    return false;
  }
  enso->style = data[1];
  enso->accent = data[2];
  enso->day = alo_get_u32(&data[4]);
  enso->ttl_min = ttl_min;
  memcpy(enso->beats, &data[12], ALO_ENSO_BEATS);
  return true;
}

size_t alo_wire_put_tlv(uint8_t *out, size_t size, size_t len, enum alo_context_type type,
                        const void *value, size_t value_len) {
  if (value_len > UINT8_MAX || len > size || size - len < 2 + value_len) {
    return len;
  }
  out[len] = (uint8_t)type;
  out[len + 1] = (uint8_t)value_len;
  if (value_len > 0) {
    memcpy(&out[len + 2], value, value_len);
  }
  return len + 2 + value_len;
}

size_t alo_wire_put_off_the_record(uint8_t out[ALO_OFF_THE_RECORD_LEN], uint16_t minutes,
                                   enum alo_event_source source) {
  uint8_t *p = prv_put_u16(out, minutes);
  *p++ = (uint8_t)source;
  *p++ = 0;
  return (size_t)(p - out);
}

//! Whole characters only: what is drawn must not be cut in the middle of one.
static bool prv_is_utf8(const uint8_t *text, size_t len) {
  size_t i = 0;

  while (i < len) {
    const uint8_t c = text[i];
    const size_t more = (c < 0x80) ? 0 : ((c & 0xE0) == 0xC0) ? 1 : ((c & 0xF0) == 0xE0) ? 2 : 3;

    // No control characters either: it is one line.
    if (c < 0x20 || c == 0x7F || (more == 3 && (c & 0xF8) != 0xF0) || more > len - i - 1) {
      return false;
    }
    for (size_t j = 1; j <= more; j++) {
      if ((text[i + j] & 0xC0) != 0x80) {
        return false;
      }
    }
    i += 1 + more;
  }
  return true;
}

bool alo_wire_get_line(const uint8_t *data, size_t len, struct alo_line *line) {
  if (len < 4 || len > 4 + ALO_LINE_MAX_LEN || data[0] >= ALO_NUM_LINES || data[1] != 0) {
    return false;
  }
  const uint16_t ttl_min = alo_get_u16(&data[2]);
  if (ttl_min == 0 || ttl_min > ALO_LINE_MAX_TTL_MIN || !prv_is_utf8(&data[4], len - 4)) {
    return false;
  }
  memset(line, 0, sizeof(*line));
  line->page = data[0];
  line->ttl_min = ttl_min;
  memcpy(line->text, &data[4], len - 4);
  return true;
}
