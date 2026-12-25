// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "../../position_source/gnss_motion_policy.hpp"

namespace kycycle_pages {

void begin();
void openHome();
void restore();
void service(uint32_t now);
void observeGnss(const gnss_motion::Sample &sample);
bool freeMapActive();
bool rideMapActive();
bool rideMapCourseUp();
void showRideZoomHint(const char *name);
bool rideInProgress();
bool swipePage(bool forward);
bool openRideData();
bool returnFromMap();

} // namespace kycycle_pages
