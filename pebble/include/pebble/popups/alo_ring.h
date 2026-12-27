/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pebble/graphics/draw/gtypes.h>
#include <pebble/services/alo/alo.h>

//! The Enso Day as one stroke of a brush, from midnight at the top. How the wearer moved makes it
//! thick or thin, and the light thins the ink. What the alo app sent colors it.
//! @param enso From alo_get_enso(), or nullptr.
//! @param ink From alo_get_ink(), or nullptr.
void alo_ring_draw(GContext *ctx, const GRect *bounds, const struct alo_enso *enso,
                   const struct alo_ink *ink);

//! A closed circle that says nothing of the day.
void alo_ring_draw_closed(GContext *ctx, const GRect *bounds);
