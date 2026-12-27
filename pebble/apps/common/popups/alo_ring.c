/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_SERVICE_ALO

#include <pbl/util/math.h>
#include <pbl/util/trig.h>

#include <pebble/graphics/draw/circle.h>
#include <pebble/graphics/draw/graphics.h>
#include <pebble/popups/alo_ring.h>
#include <pebble/services/time.h>

#define RING_MARGIN 6
#define RING_MAX    18 //!< Thickness of a beat at full level.
#define RING_MIN    2
#define STEPS       4 //!< Of the brush, each half hour.
#define SEGMENTS    (ALO_ENSO_BEATS * STEPS)

static GColor prv_tone_color(uint8_t tone, uint8_t accent) {
  static const uint8_t s_tones[] = {
    GColorLightGrayARGB8,
    GColorVividCeruleanARGB8,
    GColorMediumAquamarineARGB8,
    GColorChromeYellowARGB8,
    GColorSunsetOrangeARGB8,
    GColorLavenderIndigoARGB8,
    GColorShockingPinkARGB8,
    GColorBrightGreenARGB8,
    GColorPastelYellowARGB8,
    GColorPictonBlueARGB8,
    GColorMelonARGB8,
    GColorMintGreenARGB8,
    GColorRichBrilliantLavenderARGB8,
    GColorRajahARGB8,
    GColorCelesteARGB8,
  };

  return (GColor){.argb = (tone == 0) ? accent : s_tones[tone - 1]};
}

//! The same for the same place, so that the stroke does not flicker from minute to minute.
static uint32_t prv_grain(uint32_t segment) {
  uint32_t v = (segment + 1U) * 2654435761U;
  v ^= v >> 15;
  return v * 2246822519U;
}

//! @param inset How far in the bristles start, for an edge that is not cut with a compass.
static void prv_draw_segment(GContext *ctx, const GRect *ring, int segment, int inset,
                             int thickness, GColor color) {
  const int32_t from = (int32_t)(((int64_t)TRIG_MAX_ANGLE * segment) / SEGMENTS);
  const int32_t to = (int32_t)(((int64_t)TRIG_MAX_ANGLE * (segment + 1)) / SEGMENTS);
  const GRect edge = grect_inset_internal(*ring, (int16_t)inset, (int16_t)inset);

  graphics_context_set_fill_color(ctx, color);
  // A little over the next one, or a line shows between them.
  graphics_fill_radial(ctx, edge, GOvalScaleModeFitCircle, (uint16_t)PBL_MAX(thickness, 1), from,
                       to + (TRIG_MAX_ANGLE / 720));
}

//! From 0 to RING_MAX, with the thickness of one half hour flowing into the next.
static int prv_thickness(const struct alo_enso *enso, const struct alo_ink *ink, int beat) {
  int thickness = 0;

  if (beat < 0 || beat >= ALO_ENSO_BEATS) {
    return 0;
  }
  if (ink != nullptr && ink->motion[beat] > 0) {
    thickness = RING_MIN + (((RING_MAX - 4 - RING_MIN) * ink->motion[beat]) / 15);
  }
  if (enso != nullptr && (enso->beats[beat] & 0x0F) > 0) {
    // Style 1 keeps every beat thin, style 2 every beat full.
    const int level = enso->beats[beat] & 0x0F;
    const int told = (enso->style == 1)   ? 2 * RING_MIN
                     : (enso->style == 2) ? RING_MAX
                                          : RING_MIN + (((RING_MAX - RING_MIN) * level) / 15);
    thickness = PBL_MAX(thickness, told);
  }
  return thickness;
}

static GColor prv_color(const struct alo_enso *enso, const struct alo_ink *ink, int beat,
                        uint32_t grain) {
  if (enso != nullptr && (enso->beats[beat] & 0x0F) > 0) {
    return prv_tone_color(enso->beats[beat] >> 4, enso->accent);
  }
  // Three washes, and the grain of the paper in between them.
  const int light = (ink != nullptr) ? ink->light[beat] : 0;
  const int wash = (light * 4) + (int)(grain % 9U);
  return (wash >= 48) ? GColorWhite : (wash >= 24) ? GColorLightGray : GColorDarkGray;
}

void alo_ring_draw(GContext *ctx, const GRect *bounds, const struct alo_enso *enso,
                   const struct alo_ink *ink) {
  const GRect ring = grect_inset_internal(*bounds, RING_MARGIN, RING_MARGIN);
  const int minute = time_util_get_minute_of_day(pbl_realtime());
  const int now = (minute * SEGMENTS) / (24 * 60);

  if (enso == nullptr && ink == nullptr) {
    return; // Nothing, stale or locked: only the time.
  }
  for (int i = 0; i < SEGMENTS; i++) {
    const int beat = i / STEPS;
    const int step = i % STEPS;
    const uint32_t grain = prv_grain((uint32_t)i);
    const int here = prv_thickness(enso, ink, beat);

    if (i / STEPS == now / STEPS) {
      // The tip of the brush.
      prv_draw_segment(ctx, &ring, i, 0, RING_MAX, GColorWhite);
      continue;
    }
    if (here == 0) {
      prv_draw_segment(ctx, &ring, i, 0, RING_MIN, GColorDarkGray);
      continue;
    }
    // The first half of a beat comes from the one before, the second leads to the next.
    const int other = prv_thickness(enso, ink, (step < STEPS / 2) ? beat - 1 : beat + 1);
    const int near = (step == 0 || step == STEPS - 1) ? 3 : 1;
    const int flowing = ((here * (8 - near)) + (other * near)) / 8;
    const int inset = (int)((grain >> 8) % 3U);
    prv_draw_segment(ctx, &ring, i, inset, PBL_CLAMP(flowing - inset, RING_MIN, RING_MAX),
                     prv_color(enso, ink, beat, grain));
  }
}

void alo_ring_draw_closed(GContext *ctx, const GRect *bounds) {
  const GRect ring = grect_inset_internal(*bounds, RING_MARGIN, RING_MARGIN);

  for (int i = 0; i < SEGMENTS; i++) {
    // One stroke from the lower left: full of ink at first, dry and thin where it closes.
    const int along = (i + SEGMENTS - (SEGMENTS * 5 / 8)) % SEGMENTS;
    const uint32_t grain = prv_grain((uint32_t)i);
    const int inset = (int)((grain >> 8) % 3U);
    const int thickness = 14 - ((along * 10) / SEGMENTS);
    const bool dry = (int)(grain % SEGMENTS) < along - (SEGMENTS / 2);
    prv_draw_segment(ctx, &ring, i, inset, thickness, dry ? GColorDarkGray : GColorLightGray);
  }
}

#endif // CONFIG_SERVICE_ALO
