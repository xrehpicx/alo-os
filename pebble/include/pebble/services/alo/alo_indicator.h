/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>

#include <pebble/graphics/draw/gtypes.h>

/**
 * @defgroup services_alo_indicator Recording bar
 * @ingroup services_alo
 * @brief What tells the wearer, and whoever looks at the watch, that alo is recording: a red bar,
 * or a dot while the watch listens by itself because Ambient is on.
 *
 * The compositor draws it over every frame it sends to the display, after the apps, the
 * notifications and any other window, so nothing can cover it. The microphone only starts once a
 * frame with it has reached the display.
 * @{
 */

enum alo_indicator {
  ALO_INDICATOR_NONE = 0,
  ALO_INDICATOR_DOT, /**< The watch listens for speech, or to it, because Ambient is on. */
  ALO_INDICATOR_BAR, /**< It records what the wearer started. */
};

/** @brief Which one is to be drawn. On Main. */
enum alo_indicator alo_indicator_due(void);

/** @brief Draw it. On Main. */
void alo_indicator_draw(GContext *ctx, enum alo_indicator which);

/** @brief Told by the compositor that a frame with it is on the display. */
void alo_indicator_on_screen(enum alo_indicator which);

/** @} */
