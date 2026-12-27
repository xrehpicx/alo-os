/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pebble/services/alo/alo_wire.h>

//! Encoded speech that waits for the radio. In memory only. No hardware in here.

//! Nine seconds at 10 kbps.
#define ALO_BURST_SIZE 12288
//! Sent from here on: six seconds.
#define ALO_BURST_FLUSH 8192
//! The radio does not keep up.
#define ALO_BURST_URGENT     10240
#define ALO_BURST_MAX_LEN    70 //!< Of a frame.
#define ALO_BURST_MAX_FRAMES 8  //!< In a packet.

struct alo_burst {
  uint32_t next_seq; //!< Of the next frame that is put.
  uint32_t seq;      //!< Of the first that waits.
  bool gap;          //!< Frames were lost since the last that waits.
  size_t used;
  uint8_t data[ALO_BURST_SIZE]; //!< Length, 1; data. Each frame follows the one before.
};

void alo_burst_begin(struct alo_burst *b);
//! Puts the next frame, or counts it as lost if there is no room, or no data as it failed.
void alo_burst_put(struct alo_burst *b, const uint8_t *data, size_t len);
//! Takes a packet out. @param max Longest one. @return Its length, 0 if nothing waits.
size_t alo_burst_take(struct alo_burst *b, uint16_t stream_id, uint8_t *packet, size_t max);
