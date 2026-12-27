/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include "alo_context.h"

#include "alo_crypto.h"

#include <string.h>

bool alo_context_may_flow(const struct alo_context_gate *gate) {
  return gate->session_v2 && !gate->locked && !gate->ghost &&
         (gate->phone_state & ALO_PHONE_AMBIENT) != 0 &&
         (gate->phone_state & ALO_PHONE_PAUSED) == 0;
}

void alo_context_wipe(struct alo_context *c) {
  alo_crypto_wipe(c, sizeof(*c));
}

bool alo_context_add(struct alo_context *c, const struct alo_context_gate *gate, uint64_t utc_ms,
                     const uint8_t *tlv, size_t len) {
  if (!alo_context_may_flow(gate)) {
    alo_context_wipe(c);
    return false;
  }
  if (len == 0 || len > ALO_CONTEXT_TLV_MAX) {
    return false;
  }
  if (c->count == ALO_CONTEXT_SLOTS) {
    alo_context_pop(c);
  }
  struct alo_context_item *item = &c->items[(c->first + c->count) % ALO_CONTEXT_SLOTS];
  item->utc_ms = utc_ms;
  item->len = (uint8_t)len;
  memcpy(item->tlv, tlv, len);
  c->count++;
  return true;
}

size_t alo_context_peek(struct alo_context *c, const struct alo_context_gate *gate,
                        uint8_t out[ALO_CONTEXT_LEN]) {
  if (c->count == 0) {
    return 0;
  }
  if (!alo_context_may_flow(gate)) {
    alo_context_wipe(c);
    return 0;
  }
  const struct alo_context_item *item = &c->items[c->first];
  for (int i = 0; i < 8; i++) {
    out[i] = (uint8_t)(item->utc_ms >> (8 * i));
  }
  memcpy(&out[8], item->tlv, item->len);
  return 8U + item->len;
}

void alo_context_pop(struct alo_context *c) {
  if (c->count == 0) {
    return;
  }
  alo_crypto_wipe(&c->items[c->first], sizeof(c->items[0]));
  c->first = (uint8_t)((c->first + 1U) % ALO_CONTEXT_SLOTS);
  c->count--;
}
