/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pebble/services/alo/alo.h>

//! The brush of the Enso Day: how the wearer moved and how light it was, each half hour. It is for
//! the watchface only. Nothing sends it anywhere, and it is gone with a lock or a restart.

struct alo_ink_well {
  struct alo_ink ink;
  uint8_t beat;
  uint8_t minutes;
  uint16_t motion_sum;
  uint16_t light_sum;
};

//! Adds a minute. @param day Local days since 1970-01-01. @param minute Of the day.
void alo_ink_add(struct alo_ink_well *w, uint32_t day, uint16_t minute, enum alo_body body,
                 uint32_t lux);

//! 0 for darkness to 15 for the sun, evenly to the eye.
uint8_t alo_ink_light(uint32_t lux);
