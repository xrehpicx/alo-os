/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include "alo_burst.h"

#include <string.h>

void alo_burst_begin(struct alo_burst *b) {
  b->next_seq = 0;
  b->seq = 0;
  b->gap = false;
  b->used = 0;
}

void alo_burst_put(struct alo_burst *b, const uint8_t *data, size_t len) {
  const uint32_t seq = b->next_seq++;

  if (b->used == 0) {
    b->gap = false;
    b->seq = seq;
  }
  // A packet only says the number of its first frame. So after a loss, nothing is added until what
  // waits is gone, and the next packet starts with a number that shows the gap.
  if (b->gap || len == 0 || len > ALO_BURST_MAX_LEN || b->used + 1U + len > sizeof(b->data)) {
    b->gap = true;
    return;
  }
  b->data[b->used] = (uint8_t)len;
  memcpy(&b->data[b->used + 1U], data, len);
  b->used += 1U + len;
}

size_t alo_burst_take(struct alo_burst *b, uint16_t stream_id, uint8_t *packet, size_t max) {
  size_t taken = 0;
  uint8_t frames = 0;

  while (taken < b->used && frames < ALO_BURST_MAX_FRAMES &&
         ALO_AUDIO_HEADER_LEN + taken + 1U + b->data[taken] <= max) {
    taken += 1U + b->data[taken];
    frames++;
  }
  if (frames == 0) {
    return 0;
  }
  alo_wire_put_audio_header(packet, stream_id, b->seq, frames);
  memcpy(&packet[ALO_AUDIO_HEADER_LEN], b->data, taken);
  b->seq += frames;
  b->used -= taken;
  memmove(b->data, &b->data[taken], b->used);
  memset(&b->data[b->used], 0, taken);
  return ALO_AUDIO_HEADER_LEN + taken;
}
