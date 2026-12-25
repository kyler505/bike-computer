// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "rideTelemetryLayout.hpp"

namespace kycycle_page_layout {

using Rect = ride_telemetry_layout::Rect;
constexpr int32_t kDiameter = 466;

// Clock and status glyphs occupy the bezel band; the title gets its own
// clear line below. Every header rectangle stays inside the circular glass.
constexpr Rect kHeaderArcBounds{121, 9, 224, 31};
constexpr Rect kHeaderClock{112, 48, 58, 20};
constexpr Rect kHeaderGps{184, 48, 40, 20};
constexpr Rect kHeaderSd{230, 48, 24, 20};
constexpr Rect kHeaderBattery{260, 48, 92, 20};
constexpr Rect kHeaderTitle{106, 76, 254, 31};

constexpr Rect kPreflightRouteValue{138, 251, 184, 20};
constexpr Rect kPreflightRouteEdit{337, 233, 40, 40};

constexpr Rect kRideDataPrimaryValue{95, 184, 218, 54};
constexpr Rect kRideDataPrimaryEdit{337, 188, 44, 44};
constexpr Rect kRideDataSecondaryValue{95, 303, 218, 54};
constexpr Rect kRideDataSecondaryEdit{337, 307, 44, 44};
constexpr Rect kRideDataNext{158, 365, 44, 44};
constexpr Rect kRideDataDone{264, 365, 44, 44};
constexpr Rect kRideDataNextLabel{148, 414, 64, 18};
constexpr Rect kRideDataDoneLabel{254, 414, 64, 18};

constexpr Rect kDetailRoutePlot{95, 128, 276, 72};
constexpr Rect kDetailElevationPlot{95, 228, 276, 40};
constexpr Rect kDetailAverageMaximum{88, 334, 290, 24};
constexpr Rect kDetailExportButton{150, 366, 44, 44};
constexpr Rect kDetailBackButton{272, 366, 44, 44};
constexpr Rect kDetailExportLabel{151, 415, 48, 18};
constexpr Rect kDetailBackLabel{267, 415, 48, 18};

constexpr Rect kLivePauseButton{168, 390, 36, 36};
constexpr Rect kLiveMapButton{263, 390, 36, 36};

constexpr bool overlaps(const Rect &left, const Rect &right) {
  return left.x < right.right() && right.x < left.right() &&
         left.y < right.bottom() && right.y < left.bottom();
}

constexpr bool insideRoundDisplay(const Rect &rect) {
  return ride_telemetry_layout::cornersFitCircle(rect, kDiameter);
}

static_assert(insideRoundDisplay(kHeaderClock));
static_assert(!overlaps(kHeaderArcBounds, kHeaderClock));
static_assert(!overlaps(kHeaderArcBounds, kHeaderGps));
static_assert(!overlaps(kHeaderArcBounds, kHeaderSd));
static_assert(!overlaps(kHeaderArcBounds, kHeaderBattery));
static_assert(!overlaps(kHeaderArcBounds, kHeaderTitle));
static_assert(insideRoundDisplay(kHeaderGps));
static_assert(insideRoundDisplay(kHeaderSd));
static_assert(insideRoundDisplay(kHeaderBattery));
static_assert(insideRoundDisplay(kHeaderTitle));
static_assert(!overlaps(kHeaderTitle, kHeaderClock));
static_assert(!overlaps(kHeaderTitle, kHeaderGps));
static_assert(!overlaps(kHeaderTitle, kHeaderSd));
static_assert(!overlaps(kHeaderTitle, kHeaderBattery));
static_assert(insideRoundDisplay(kPreflightRouteValue));
static_assert(insideRoundDisplay(kPreflightRouteEdit));
static_assert(!overlaps(kPreflightRouteValue, kPreflightRouteEdit));
static_assert(insideRoundDisplay(kRideDataPrimaryValue));
static_assert(insideRoundDisplay(kRideDataSecondaryValue));
static_assert(insideRoundDisplay(kRideDataPrimaryEdit));
static_assert(insideRoundDisplay(kRideDataSecondaryEdit));
static_assert(!overlaps(kRideDataPrimaryValue, kRideDataPrimaryEdit));
static_assert(!overlaps(kRideDataSecondaryValue, kRideDataSecondaryEdit));
static_assert(insideRoundDisplay(kRideDataNextLabel));
static_assert(insideRoundDisplay(kRideDataDoneLabel));
static_assert(insideRoundDisplay(kRideDataNext));
static_assert(insideRoundDisplay(kRideDataDone));
static_assert(insideRoundDisplay(kDetailAverageMaximum));
static_assert(kDetailAverageMaximum.bottom() + 8 <= kDetailExportButton.y);
static_assert(kDetailAverageMaximum.bottom() + 8 <= kDetailBackButton.y);
static_assert(!overlaps(kDetailExportButton, kDetailExportLabel));
static_assert(insideRoundDisplay(kDetailExportButton));
static_assert(insideRoundDisplay(kDetailBackButton));
static_assert(!overlaps(kDetailBackButton, kDetailBackLabel));
static_assert(insideRoundDisplay(kDetailExportLabel));
static_assert(insideRoundDisplay(kDetailBackLabel));
static_assert(kDetailExportLabel.y >= kDetailAverageMaximum.bottom());
static_assert(kDetailBackLabel.y >= kDetailAverageMaximum.bottom());
static_assert(insideRoundDisplay(kLivePauseButton));
static_assert(insideRoundDisplay(kLiveMapButton));

} // namespace kycycle_page_layout
