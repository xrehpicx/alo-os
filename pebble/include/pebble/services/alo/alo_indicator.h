/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>

#include <pebble/graphics/draw/gtypes.h>

/**
 * @defgroup services_alo_indicator Recording bar
 * @ingroup services_alo
 * @brief What tells the wearer, and whoever looks at the watch, that alo is recording.
 *
 * The compositor draws it over every frame it sends to the display, after the apps, the
 * notifications and any other window, so nothing can cover it. The microphone only starts once a
 * frame with it has reached the display.
 * @{
 */

/** @brief Whether it is to be drawn. On Main. */
bool alo_indicator_is_visible(void);

/** @brief Draw it. On Main. */
void alo_indicator_draw(GContext *ctx);

/** @brief Told by the compositor that a frame with it is on the display. */
void alo_indicator_on_screen(void);

/** @} */
