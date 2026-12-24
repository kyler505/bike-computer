// SPDX-License-Identifier: GPL-3.0-only
#ifdef KYCYCLE_STANDALONE_UI

#include "kycyclePages.hpp"
#include "globalGuiDef.h"
#include "mainScr.hpp"
#include "waitingScr.hpp"
#include "../../ble_navigation/ble_navigation.hpp"
#include "../../display_power/display_power.hpp"
#include "../../gps/gps.hpp"
#include "../../kycycle_ride/ride_history.hpp"
#include "../../lvgl/src/lvglSetup.hpp"
#include "../../storage/storage.hpp"

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

extern Storage storage;
extern Gps gps;
LV_IMAGE_DECLARE(navup);

namespace kycycle_pages {
namespace {
using kycycle_ride::History;
using kycycle_ride::Phase;

enum class Page : uint8_t {
  Home, History, Settings, FreeMap, Ride, Navigation, Controls, RideData
};
enum class Action {
  None, Home, Ride, PreviousPage, NextPage, Start, Pause, Resume, Save, Map,
  Controls, RideData, ToggleSidebar, ToggleOrientation, Older, Newer, Darker, Brighter
};
constexpr int kPeerCount = static_cast<int>(Page::FreeMap) + 1;

constexpr uint32_t kLime = 0xCEFA69;
constexpr uint32_t kWhite = 0xF6F8F4;
constexpr uint32_t kMuted = 0xAAB3AE;
constexpr uint32_t kSurface = 0x19211E;
constexpr uint32_t kWarning = 0xF8CA82;
constexpr size_t kQueueSize = 16;

Page page = Page::Home;
Action pending = Action::None;
lv_obj_t *screen = nullptr;
lv_obj_t *mapPageIndicator = nullptr;
lv_obj_t *rideStatus = nullptr;
lv_obj_t *rideMetrics = nullptr;
lv_obj_t *dataSpeed = nullptr;
lv_obj_t *dataTime = nullptr;
lv_obj_t *dataDistance = nullptr;
lv_obj_t *rideHud = nullptr;
lv_obj_t *sidebar = nullptr;
lv_obj_t *hudSpeed = nullptr;
lv_obj_t *turnArrow = nullptr;
lv_obj_t *turnDistance = nullptr;
lv_obj_t *remaining = nullptr;
lv_obj_t *recordDot = nullptr;
lv_obj_t *mapWarning = nullptr;
lv_obj_t *zoomHint = nullptr;
bool sidebarVisible = true;
bool courseUp = true;
uint32_t zoomHintAt = 0;
uint32_t lastRideRefresh = 0;
kycycle_ride::Recorder recorder;
#ifdef KYCYCLE_USB_GPS
History history("/sdcard/kycycle-simulated");
#else
History history("/sdcard/kycycle");
#endif
History::Entry historyEntry;
History::Result historyResult = History::Result::Empty;
StaticQueue_t queueStorage;
alignas(gnss_motion::Sample) uint8_t queueBytes[kQueueSize * sizeof(gnss_motion::Sample)];
QueueHandle_t samples = nullptr;

void queueAction(lv_event_t *event) {
  pending = static_cast<Action>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
}

lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t &font,
                uint32_t color, int y) {
  lv_obj_t *obj = lv_label_create(parent);
  lv_obj_set_style_text_font(obj, &font, 0);
  lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
  lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_text_static(obj, text);
  lv_obj_align(obj, LV_ALIGN_TOP_MID, 0, y);
  return obj;
}

void drawPageDots(lv_obj_t *parent, Page current, int y) {
  for (int i = 0; i < kPeerCount; ++i) {
    const bool active = i == static_cast<int>(current);
    lv_obj_t *dot = lv_obj_create(parent);
    lv_obj_remove_style_all(dot);
    lv_obj_remove_flag(dot, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_size(dot, active ? 14 : 6, 6);
    lv_obj_align(dot, LV_ALIGN_TOP_MID, i * 20 - 30, y);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(active ? kLime : 0x64716B), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
  }
}

void button(const char *text, Action action, int x, int y, int width,
            bool primary = false, bool hold = false) {
  lv_obj_t *obj = lv_button_create(screen);
  lv_obj_remove_style_all(obj);
  lv_obj_set_size(obj, width, 52);
  lv_obj_align(obj, LV_ALIGN_TOP_MID, x, y);
  lv_obj_set_style_radius(obj, 14, 0);
  lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(obj, lv_color_hex(primary ? kLime : kSurface), 0);
  lv_obj_set_style_bg_color(obj, lv_color_hex(primary ? 0x9FCA42 : 0x303D36), LV_STATE_PRESSED);
  lv_obj_t *caption = label(obj, text, lv_font_montserrat_24, primary ? 0x0B1307 : kWhite, 0);
  lv_obj_center(caption);
  lv_obj_add_event_cb(obj, queueAction, hold ? LV_EVENT_LONG_PRESSED : LV_EVENT_SHORT_CLICKED,
                      reinterpret_cast<void *>(static_cast<uintptr_t>(action)));
}

void setStatus(lv_obj_t *obj, const char *text) {
  if (std::strcmp(lv_label_get_text(obj), text) != 0)
    lv_label_set_text_static(obj, text);
}

void formatMetrics(char (&text)[64], uint32_t activeMs, double distanceMeters) {
  const uint32_t seconds = activeMs / 1000;
  const unsigned long tenthsMiles = std::lround(distanceMeters / 160.9344);
  std::snprintf(text, sizeof(text), "%lu:%02lu   /   %lu.%lu mi",
                static_cast<unsigned long>(seconds / 60), static_cast<unsigned long>(seconds % 60),
                tenthsMiles / 10, tenthsMiles % 10);
}

bool hasReceiverFix(uint32_t now) {
  const auto &position = gps.presentationSample;
  return position.source == RidePositionSource::HardwareNmea && position.fresh(now);
}

void setValue(lv_obj_t *obj, const char *text) {
  if (std::strcmp(lv_label_get_text(obj), text) != 0)
    lv_label_set_text(obj, text);
}

void setVisible(lv_obj_t *obj, bool visible) {
  if (visible)
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
  else
    lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

void updatePreRide(uint32_t now) {
#ifdef KYCYCLE_USB_GPS
  setStatus(rideStatus, hasReceiverFix(now) ? "Simulated GPS ready" : "Waiting for USB GPS");
#else
  setStatus(rideStatus, hasReceiverFix(now) ? "GPS ready" : "Waiting for GPS");
#endif
  setStatus(rideMetrics, storage.getSdLoaded() ? "microSD ready" : "Insert a microSD card");
}

void updateSpeed(lv_obj_t *obj, uint32_t now) {
  const auto &position = gps.presentationSample;
  if (!hasReceiverFix(now) || !position.speedAvailable) {
    setStatus(obj, "--");
    return;
  }
  char text[16];
  const auto mph = std::lround(position.speedTenthsKmh / 16.09344);
  std::snprintf(text, sizeof(text), "%ld", mph);
  setValue(obj, text);
}

void formatMiles(char (&text)[24], double meters) {
  const unsigned long tenths = std::lround(meters / 160.9344);
  std::snprintf(text, sizeof(text), "%lu.%lu mi", tenths / 10, tenths % 10);
}

void updateRideData(uint32_t now) {
  const auto summary = recorder.summary(now);
  updateSpeed(dataSpeed, now);
  const auto seconds = static_cast<unsigned long>(summary.activeMs / 1000);
  char text[24];
  if (seconds >= 3600)
    std::snprintf(text, sizeof(text), "%lu:%02lu:%02lu", seconds / 3600,
                  seconds / 60 % 60, seconds % 60);
  else
    std::snprintf(text, sizeof(text), "%lu:%02lu", seconds / 60, seconds % 60);
  setValue(dataTime, text);
  formatMiles(text, summary.distanceMeters);
  setValue(dataDistance, text);
}

lv_obj_t *hudSurface(lv_obj_t *parent) {
  lv_obj_t *obj = lv_obj_create(parent);
  lv_obj_remove_style_all(obj);
  lv_obj_remove_flag(obj, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
  return obj;
}

void placeHudLabel(lv_obj_t *obj, int x, int y) {
  lv_obj_align(obj, LV_ALIGN_TOP_MID, x, y);
  lv_obj_set_style_bg_color(obj, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_hor(obj, 8, 0);
  lv_obj_set_style_pad_ver(obj, 3, 0);
  lv_obj_set_style_radius(obj, 8, 0);
}

void createRideHud(lv_obj_t *parent) {
  rideHud = hudSurface(parent);
  lv_obj_set_size(rideHud, lv_pct(100), lv_pct(100));
  sidebar = hudSurface(rideHud);
  lv_obj_set_size(sidebar, 107, 224);
  lv_obj_set_pos(sidebar, 53, 121);
  lv_obj_set_style_radius(sidebar, 16, 0);
  lv_obj_set_style_bg_color(sidebar, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(sidebar, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(sidebar, 1, 0);
  lv_obj_set_style_border_color(sidebar, lv_color_hex(kSurface), 0);
  turnArrow = lv_image_create(sidebar);
  lv_image_set_src(turnArrow, &navup);
  lv_image_set_scale(turnArrow, 102);
  lv_obj_set_style_image_recolor(turnArrow, lv_color_hex(kLime), 0);
  lv_obj_set_style_image_recolor_opa(turnArrow, LV_OPA_COVER, 0);
  lv_obj_align(turnArrow, LV_ALIGN_TOP_MID, 0, -26);
  turnDistance = label(sidebar, "", lv_font_montserrat_16, kLime, 55);
  hudSpeed = label(sidebar, "--", lv_font_montserrat_38, kWhite, 86);
  label(sidebar, "mph", lv_font_montserrat_16, kMuted, 132);
  remaining = label(sidebar, "", lv_font_montserrat_16, kWhite, 177);
  recordDot = hudSurface(rideHud);
  lv_obj_set_size(recordDot, 10, 10);
  lv_obj_align(recordDot, LV_ALIGN_TOP_MID, 0, 38);
  lv_obj_set_style_radius(recordDot, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(recordDot, LV_OPA_COVER, 0);
  mapWarning = label(rideHud, "", lv_font_montserrat_16, kWarning, 0);
  placeHudLabel(mapWarning, 0, 56);
  zoomHint = label(rideHud, "", lv_font_montserrat_16, kWhite, 0);
  placeHudLabel(zoomHint, 0, 373);
  setVisible(zoomHint, false);
#ifdef KYCYCLE_SIMULATED_GPS
  placeHudLabel(label(rideHud, "Simulated GPS", lv_font_montserrat_16, kMuted, 0), 0, 406);
#endif
}

void updateRideHud(uint32_t now) {
  const Phase phase = recorder.phase();
  const bool paused = phase == Phase::Paused || phase == Phase::AutoPaused;
  const lv_color_t dotColor = lv_color_hex(paused ? kWarning : 0xFF504F);
  if (!lv_color_eq(lv_obj_get_style_bg_color(recordDot, 0), dotColor))
    lv_obj_set_style_bg_color(recordDot, dotColor, 0);
  const bool hasFix = hasReceiverFix(now);
  const char *warning = nullptr;
  if (phase == Phase::Paused)
    warning = hasFix ? "Paused" : "Paused / No GPS";
  else if (phase == Phase::AutoPaused)
    warning = hasFix ? "Auto-paused" : "Auto-paused / No GPS";
  else if (!hasFix)
    warning = "No GPS fix";
  setVisible(mapWarning, warning != nullptr);
  if (warning)
    setStatus(mapWarning, warning);
  if (now - zoomHintAt >= 900)
    setVisible(zoomHint, false);
  if (!sidebarVisible)
    return;

  updateSpeed(hudSpeed, now);
  const bool hasTurn = hasCurrentNavigationData();
  setVisible(turnArrow, hasTurn);
  setVisible(turnDistance, hasTurn);
  if (hasTurn) {
    const auto turn = getCurrentNavigationData();
    int16_t angle = 0;
    switch (turn.iconID) {
    case 2: angle = 2700; break;
    case 3: angle = 900; break;
    case 4: angle = 1800; break;
    default: break;
    }
    if (lv_image_get_rotation(turnArrow) != angle)
      lv_image_set_rotation(turnArrow, angle);
    char text[24];
    if (turn.distance < 160)
      std::snprintf(text, sizeof(text), "%ld ft", std::lround(turn.distance * 3.28084));
    else
      formatMiles(text, turn.distance);
    setValue(turnDistance, text);
  }

  const bool hasRemaining = hasTurn && gps.gpsData.hasRouteRemaining;
  setVisible(remaining, hasRemaining);
  if (hasRemaining) {
    char text[24];
    formatMiles(text, gps.gpsData.routeRemaining);
    setValue(remaining, text);
  }
}

void render(const char *notice = nullptr) {
  if (!screen) {
    screen = lv_obj_create(nullptr);
    lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(screen, [](lv_event_t *event) {
      auto *input = lv_event_get_indev(event);
      const auto direction = lv_indev_get_gesture_dir(input);
      if (direction == LV_DIR_LEFT || direction == LV_DIR_RIGHT) {
        if (swipePage(direction == LV_DIR_LEFT))
          lv_indev_wait_release(input);
      } else if ((page == Page::Controls && direction == LV_DIR_TOP) ||
                 (page == Page::RideData && direction == LV_DIR_BOTTOM)) {
        pending = Action::Map;
        lv_indev_wait_release(input);
      }
    }, LV_EVENT_GESTURE, nullptr);
  }
  lv_obj_clean(screen);
  rideStatus = nullptr;
  rideMetrics = nullptr;
  isMainScreen = false;
  if (lv_screen_active() != screen)
    lv_screen_load(screen);

  switch (page) {
  case Page::Home:
    label(screen, "Kycycle", lv_font_montserrat_38, kWhite, 136);
    button(rideInProgress() ? "Current Ride" : "Ride", Action::Ride, 0, 231, 222, true);
    label(screen, "Swipe to browse", lv_font_montserrat_16, kMuted, 347);
    break;
  case Page::Controls: {
    label(screen, "Control Center", lv_font_montserrat_32, kWhite, 76);
    button(sidebarVisible ? "Hide Sidebar" : "Show Sidebar", Action::ToggleSidebar, 0, 136, 252);
    button(courseUp ? "Heading up" : "North up", Action::ToggleOrientation, 0, 198, 252);
    if (recorder.phase() == Phase::Paused) {
      button("Resume Ride", Action::Resume, 0, 260, 252, true);
      button("Hold to Save", Action::Save, 0, 322, 232, false, true);
    } else {
      button("Pause Ride", Action::Pause, 0, 260, 252, true);
    }
    label(screen, notice ? notice : "Swipe up for map", lv_font_montserrat_16,
          notice ? kWarning : kMuted, 390);
    return;
  }
  case Page::RideData: {
    label(screen, "Ride Data", lv_font_montserrat_24, kWhite, 79);
    dataSpeed = label(screen, "", lv_font_montserrat_38, kWhite, 132);
    label(screen, "mph", lv_font_montserrat_16, kMuted, 181);
    const auto metric = [](const char *caption, int x) {
      auto *value = label(screen, "", lv_font_montserrat_24, kWhite, 239);
      lv_obj_align(value, LV_ALIGN_TOP_MID, x, 239);
      auto *name = label(screen, caption, lv_font_montserrat_16, kMuted, 281);
      lv_obj_align(name, LV_ALIGN_TOP_MID, x, 281);
      return value;
    };
    dataTime = metric("Moving time", -82);
    dataDistance = metric("Distance", 82);
    label(screen, "Swipe down for map", lv_font_montserrat_16, kMuted, 366);
    updateRideData(millis());
    return;
  }
  case Page::Ride: {
    label(screen, "Ride", lv_font_montserrat_38, kWhite, 77);
    rideStatus = label(screen, "", lv_font_montserrat_16, kMuted, 130);
    rideMetrics = label(screen, "", lv_font_montserrat_16, kMuted, 158);
    button("Start Ride", Action::Start, 0, 218, 238, true);
    updatePreRide(millis());
    break;
  }
  case Page::History: {
    label(screen, "History", lv_font_montserrat_38, kWhite, 77);
    if (historyResult != History::Result::Found) {
      label(screen, historyResult == History::Result::Empty ? "No saved rides" : "Ride history unavailable",
            lv_font_montserrat_24, kWhite, 184);
      label(screen, storage.getSdLoaded() ? "Completed rides appear here" : "Insert a microSD card",
            lv_font_montserrat_16, kMuted, 221);
      break;
    }
    char text[64];
    std::snprintf(text, sizeof(text), "Ride %lu", static_cast<unsigned long>(historyEntry.id));
    lv_label_set_text(label(screen, "", lv_font_montserrat_24, kWhite, 153), text);
    formatMetrics(text, historyEntry.activeMs, historyEntry.distanceMeters);
    lv_label_set_text(label(screen, "", lv_font_montserrat_24, kWhite, 198), text);
    History::Entry adjacent;
    if (history.read(History::Direction::Older, historyEntry.id, adjacent) == History::Result::Found)
      button("Older", Action::Older, -65, 266, 116);
    if (history.read(History::Direction::Newer, historyEntry.id, adjacent) == History::Result::Found)
      button("Newer", Action::Newer, 65, 266, 116);
    break;
  }
  case Page::Settings: {
    label(screen, "Settings", lv_font_montserrat_38, kWhite, 77);
    label(screen, "Brightness", lv_font_montserrat_18, kMuted, 144);
    char text[8];
    std::snprintf(text, sizeof(text), "%u%%", displayPowerManager.savedBrightnessPercent());
    lv_label_set_text(label(screen, "", lv_font_montserrat_38, kWhite, 181), text);
    button("Dimmer", Action::Darker, -70, 251, 126);
    button("Brighter", Action::Brighter, 70, 251, 126);
    break;
  }
  case Page::FreeMap:
    label(screen, "Free Map", lv_font_montserrat_38, kWhite, 77);
    label(screen, "Ride in progress", lv_font_montserrat_24, kWhite, 184);
    label(screen, "Save your ride to use Free Map", lv_font_montserrat_16, kMuted, 221);
    break;
  case Page::Navigation:
    return;
  }
  if (notice)
    label(screen, notice, lv_font_montserrat_16, kWarning, 322);
  if (page == Page::Ride)
    button("Home", Action::Home, 0, 351, 130);
  else
    drawPageDots(screen, page, 378);
}

void showMap(Page destination) {
  page = destination;
  loadMainScreen();
#ifdef KYCYCLE_SIMULATED_GPS
  static lv_obj_t *source = nullptr;
  if (!source && destination == Page::FreeMap)
    source = label(lv_screen_active(), "Simulated GPS", lv_font_montserrat_16, kWarning, 44);
  if (source)
    setVisible(source, destination == Page::FreeMap);
#endif
  setVisible(notifyBarIcons, destination == Page::FreeMap);
  setVisible(notifyBarHour, destination == Page::FreeMap);
  if (destination == Page::Navigation) {
    if (!rideHud)
      createRideHud(lv_screen_active());
    setVisible(rideHud, true);
    setVisible(sidebar, sidebarVisible);
    setVisible(zoomHint, false);
    updateRideHud(millis());
  } else if (rideHud) {
    setVisible(rideHud, false);
  }
  if (destination == Page::FreeMap) {
    if (!mapPageIndicator) {
      mapPageIndicator = lv_obj_create(lv_screen_active());
      lv_obj_remove_style_all(mapPageIndicator);
      lv_obj_remove_flag(mapPageIndicator, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
      lv_obj_set_size(mapPageIndicator, 120, 44);
      lv_obj_align(mapPageIndicator, LV_ALIGN_TOP_MID, 0, 348);
      lv_obj_set_style_radius(mapPageIndicator, 8, 0);
      lv_obj_set_style_bg_color(mapPageIndicator, lv_color_black(), 0);
      lv_obj_set_style_bg_opa(mapPageIndicator, LV_OPA_80, 0);
      label(mapPageIndicator, "Free Map", lv_font_montserrat_16, kWhite, 4);
      drawPageDots(mapPageIndicator, Page::FreeMap, 30);
    }
    lv_obj_remove_flag(mapPageIndicator, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(mapPageIndicator);
  } else if (mapPageIndicator) {
    lv_obj_add_flag(mapPageIndicator, LV_OBJ_FLAG_HIDDEN);
  }
}

void readHistory(History::Direction direction) {
  History::Entry entry;
  if (!storage.getSdLoaded()) {
    historyResult = History::Result::Empty;
    return;
  }
  const auto result = history.read(direction, historyEntry.id, entry);
  if (result == History::Result::Found)
    historyEntry = entry;
  if (direction == History::Direction::Newest || result != History::Result::Empty)
    historyResult = result;
}

void apply(Action action, uint32_t now) {
  switch (action) {
  case Action::Home: page = Page::Home; break;
  case Action::Ride:
    if (rideInProgress()) {
      showMap(Page::Navigation);
      return;
    }
    page = Page::Ride;
    break;
  case Action::Controls: page = Page::Controls; break;
  case Action::RideData: page = Page::RideData; break;
  case Action::ToggleSidebar: sidebarVisible = !sidebarVisible; break;
  case Action::ToggleOrientation: courseUp = !courseUp; break;
  case Action::PreviousPage:
  case Action::NextPage: {
    const int index = static_cast<int>(page) +
                      (action == Action::NextPage ? 1 : -1);
    if (index < 0 || index >= kPeerCount)
      return;
    page = static_cast<Page>(index);
    if (page == Page::History)
      readHistory(History::Direction::Newest);
    if (page == Page::FreeMap && !rideInProgress()) {
      showMap(page);
      return;
    }
    break;
  }
  case Action::Map: showMap(Page::Navigation); return;
  case Action::Start:
    if (!storage.getSdLoaded() || !history.prepare()) {
      render("Writable microSD required");
      return;
    }
    recorder.start(now);
    showMap(Page::Navigation);
    return;
  case Action::Pause: recorder.pause(now); break;
  case Action::Resume:
    recorder.start(now);
    showMap(Page::Navigation);
    return;
  case Action::Save:
    if (recorder.phase() != Phase::Paused)
      return;
    if (!storage.getSdLoaded() || !history.save(recorder.summary(now))) {
      render("Could not save. Hold to retry.");
      return;
    }
    recorder.finish(now);
    recorder.resetFinished();
    page = Page::History;
    readHistory(History::Direction::Newest);
    break;
  case Action::Older: readHistory(History::Direction::Older); break;
  case Action::Newer: readHistory(History::Direction::Newer); break;
  case Action::Darker:
  case Action::Brighter:
    if (!displayPowerManager.requestUserBrightness(displayPowerManager.savedBrightnessPercent() +
                                                   (action == Action::Darker ? -10 : 10))) {
      render("Could not save brightness");
      return;
    }
    break;
  case Action::None: return;
  }
  render();
}
} // namespace

void begin() {
  samples = xQueueCreateStatic(kQueueSize, sizeof(gnss_motion::Sample), queueBytes, &queueStorage);
}

void openHome() { render(); }

void restore() {
  if ((page == Page::FreeMap && !rideInProgress()) || page == Page::Navigation)
    showMap(page);
  else
    render();
}

void observeGnss(const gnss_motion::Sample &sample) {
  // Only physical receiver observations feed the recorder, not phone fixes.
  (void)xQueueSend(samples, &sample, 0);
}

void service(uint32_t now) {
  gnss_motion::Sample sample;
  for (size_t i = 0; i < kQueueSize && xQueueReceive(samples, &sample, 0) == pdTRUE; ++i)
    recorder.observe(sample, millis());
  recorder.tick(millis());
  if (lv_screen_active() == waitingScreen) {
    pending = Action::None;
    return;
  }
  if (pending != Action::None) {
    const Action action = pending;
    pending = Action::None;
    apply(action, now);
  }
  if (now - lastRideRefresh >= 250) {
    lastRideRefresh = now;
    if (page == Page::Ride)
      updatePreRide(now);
    else if (page == Page::RideData)
      updateRideData(now);
    else if (page == Page::Navigation)
      updateRideHud(now);
  }
}

bool freeMapActive() { return page == Page::FreeMap; }
bool rideMapActive() { return page == Page::Navigation; }
bool rideMapCourseUp() { return courseUp; }

void showRideZoomHint(const char *name) {
  zoomHintAt = millis();
  setStatus(zoomHint, name);
  setVisible(zoomHint, true);
}
bool rideInProgress() { return recorder.phase() != Phase::Idle; }

bool swipePage(bool forward) {
  if (static_cast<int>(page) >= kPeerCount)
    return false;
  pending = forward ? Action::NextPage : Action::PreviousPage;
  return true;
}

bool openRideData() {
  if (!isMainScreen || !rideMapActive())
    return false;
  pending = Action::RideData;
  return true;
}

bool returnFromMap() {
  if (!isMainScreen)
    return false;
  if (page == Page::FreeMap)
    pending = Action::Home;
  else if (rideMapActive())
    pending = Action::Controls;
  else
    return false;
  return true;
}

} // namespace kycycle_pages
#endif
