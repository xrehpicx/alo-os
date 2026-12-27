/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pebble/services/alo/alo_wire.h>

//! What happened around the wearer, on its way to the phone. Unlike marks, which are kept until the
//! phone has them, this is in memory only and gone at the first doubt. Its caller serializes.

#define ALO_CONTEXT_SLOTS 6

struct alo_context_item {
  uint64_t utc_ms;
  uint8_t len;
  uint8_t tlv[ALO_CONTEXT_TLV_MAX];
};

struct alo_context {
  struct alo_context_item items[ALO_CONTEXT_SLOTS];
  uint8_t first;
  uint8_t count;
};

//! What has to be true at the moment something happens for it to be kept, and again at the moment
//! it is sent. There is no "later": what is dropped is never made up for.
struct alo_context_gate {
  bool session_v2;
  uint16_t phone_state; //!< ALO_PHONE_* as the phone last said, 0 when it did not.
  bool locked;
  bool ghost;
};
bool alo_context_may_flow(const struct alo_context_gate *gate);

//! Forgets everything, for good.
void alo_context_wipe(struct alo_context *c);
//! Keeps an item. The oldest goes when there is no room.
//! @return false, with nothing kept, if the gate is shut. What was there is wiped then.
bool alo_context_add(struct alo_context *c, const struct alo_context_gate *gate, uint64_t utc_ms,
                     const uint8_t *tlv, size_t len);
//! Writes the payload of the next CONTEXT. @return Its length, 0 for none. Wipes if the gate shut.
size_t alo_context_peek(struct alo_context *c, const struct alo_context_gate *gate,
                        uint8_t out[ALO_CONTEXT_LEN]);
//! Forgets the one that alo_context_peek() gave.
void alo_context_pop(struct alo_context *c);
