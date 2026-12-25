// SPDX-License-Identifier: GPL-3.0-only
#ifdef KYCYCLE_STANDALONE_UI

#include "kycyclePages.hpp"
#include "globalGuiDef.h"
#include "mainScr.hpp"
#include "rideMetricTypography.hpp"
#include "kycyclePageLayout.hpp"
#include "ride_stats_widget.hpp"
#include "rideTelemetryScr.hpp"
#include "waitingScr.hpp"
#include "../../battery/battery.hpp"
#include "../../ble_navigation/ble_navigation.hpp"
#include "../../ble_navigation/screen_configuration.hpp"
#include "../../display_power/display_power.hpp"
#include "../../gps/gps.hpp"
#include "../../i18n/i18n.hpp"
#include "../../kycycle_ride/course.hpp"
#include "../../kycycle_ride/ride_history.hpp"
#include "../../lvgl/src/lvglSetup.hpp"
#include "../../route_overlay/route_overlay.hpp"
#include "../../storage/storage.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/stat.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

extern Storage storage;
extern Gps gps;
extern Battery battery;
LV_IMAGE_DECLARE(navup);

namespace kycycle_pages {
namespace {
using kycycle_ride::History;
using kycycle_ride::Phase;
using kycycle_ride::Recorder;
using kycycle_ride::TrackPreview;

enum class Page : uint8_t {
  Home, History, Settings, FreeMap, Ride, Navigation, Controls, RideData, Routes,
  HistoryDetail, Summary, DataFields
};
enum class Action {
  None, Home, Ride, History, Settings, PreviousPage, NextPage, Start, Pause,
  Resume, Save, Map, Controls, RideData, ToggleSidebar, ToggleOrientation,
  Darker, Brighter, Routes, SelectRoute, RouteOlder, RouteNewer,
  SelectHistory, HistoryOlder, HistoryNewer, HistoryBack, Export,
  SummaryHistory, DataFields, DataFieldsBack, CycleMetricLeft, CycleMetricRight,
  DataFieldsNext
};
constexpr int kPeerCount = static_cast<int>(Page::FreeMap) + 1;
uint8_t dataPageIndex = 0;

constexpr uint32_t kAccentBlue = 0x0088FF;
constexpr uint32_t kWhite = 0xF6F8F4;
constexpr uint32_t kMuted = 0xAAB3AE;

constexpr uint32_t kWarning = 0xF8CA82;
constexpr size_t kQueueSize = 16;

Page page = Page::Home;
Action pending = Action::None;
lv_obj_t *screen = nullptr;
lv_obj_t *topClock = nullptr;
lv_obj_t *topGps = nullptr;
lv_obj_t *topSd = nullptr;
lv_obj_t *topBattery = nullptr;
uint32_t topHeaderUpdatedAt = 0;
lv_obj_t *mapHeader = nullptr;
lv_obj_t *mapPageIndicator = nullptr;
struct RouteFileEntry {
  char name[64];
  char path[112];
};
constexpr size_t kRouteFileRows = 3;
constexpr size_t kRouteFileCapacity = 32;
RouteFileEntry routeFiles[kRouteFileCapacity];
size_t routeFileCount = 0;
size_t routePageIndex = 0;
uint8_t pendingRouteIndex = 0;
lv_obj_t *readyGps = nullptr;
lv_obj_t *readyStorage = nullptr;
lv_obj_t *readyCourse = nullptr;
lv_obj_t *readyBattery = nullptr;
std::array<lv_obj_t *, 4> readinessIcons{};

Phase controlsShownPhase = Phase::Idle;
lv_obj_t *rideHud = nullptr;
lv_obj_t *sidebar = nullptr;
lv_obj_t *hudSpeed = nullptr;
lv_obj_t *hudUnit = nullptr;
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
#if defined(KYCYCLE_USB_GPS) || defined(KYCYCLE_SIMULATED_GPS)
History history("/sdcard/kycycle-simulated");
#else
History history("/sdcard/kycycle");
#endif
constexpr size_t kHistoryRows = 3;
History::Entry historyList[kHistoryRows];
size_t historyListCount = 0;
History::Result historyListResult = History::Result::Empty;
History::Entry historyEntry;
History::Result historyDetailResult = History::Result::Empty;
TrackPreview historyPreview;
uint8_t pendingHistoryIndex = 0;
bool recoveredNotice = false;
uint32_t recoveredRideId = 0;
uint32_t lastTrackSampleMs = 0;
bool haveLastTrackSample = false;
StaticQueue_t queueStorage;
alignas(gnss_motion::Sample) uint8_t queueBytes[kQueueSize * sizeof(gnss_motion::Sample)];
QueueHandle_t samples = nullptr;

void queueAction(lv_event_t *event) {
  pending = static_cast<Action>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
}

void queueRoute(lv_event_t *event) {
  pendingRouteIndex = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  pending = Action::SelectRoute;
}

void queueHistory(lv_event_t *event) {
  pendingHistoryIndex = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  pending = Action::SelectHistory;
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
    lv_obj_set_style_bg_color(dot, lv_color_hex(active ? kAccentBlue : 0x64716B), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
  }
}

void setStatus(lv_obj_t *obj, const char *text) {
  if (std::strcmp(lv_label_get_text(obj), text) != 0)
    lv_label_set_text(obj, text);
}
lv_obj_t *labelAt(lv_obj_t *parent, const char *text, const lv_font_t &font,
                  uint32_t color, int x, int y, int width, int height,
                  lv_text_align_t alignment = LV_TEXT_ALIGN_CENTER) {
  lv_obj_t *obj = lv_label_create(parent);
  lv_obj_set_pos(obj, x, y);
  lv_obj_set_size(obj, width, height);
  lv_obj_set_style_text_font(obj, &font, 0);
  lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
  lv_obj_set_style_text_align(obj, alignment, 0);
  lv_label_set_long_mode(obj, LV_LABEL_LONG_CLIP);
  lv_label_set_text(obj, text);
  return obj;
}

void setTextColor(lv_obj_t *obj, uint32_t color) {
  if (obj)
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
}

void drawBezelArc(lv_obj_t *parent) {
  constexpr size_t kPointCount = 25;
  static std::array<lv_point_precise_t, kPointCount> points{};
  static bool initialized = false;
  if (!initialized) {
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kStartDegrees = 240.0;
    constexpr double kSweepDegrees = 60.0;
    constexpr double kRadius = 224.0;
    for (size_t index = 0; index < points.size(); ++index) {
      const double degrees =
          kStartDegrees + kSweepDegrees * index / (points.size() - 1);
      const double radians = degrees * kPi / 180.0;
      points[index] = {
          static_cast<int32_t>(std::lround(233.0 + kRadius * std::cos(radians))),
          static_cast<int32_t>(std::lround(233.0 + kRadius * std::sin(radians)))};
    }
    initialized = true;
  }
  lv_obj_t *arc = lv_line_create(parent);
  lv_obj_remove_style_all(arc);
  lv_obj_set_pos(arc, 0, 0);
  lv_obj_set_size(arc, 466, 466);
  lv_line_set_points(arc, points.data(), static_cast<uint32_t>(points.size()));
  lv_obj_set_style_line_color(arc, lv_color_hex(0x34414C), 0);
  lv_obj_set_style_line_opa(arc, LV_OPA_80, 0);
  lv_obj_set_style_line_width(arc, 1, 0);
  lv_obj_set_style_line_rounded(arc, true, 0);
  lv_obj_clear_flag(arc, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
}

void formatClock(char (&text)[8]) {
  const time_t epoch = std::time(nullptr);
  struct tm local{};
  if (epoch <= 0 || localtime_r(&epoch, &local) == nullptr) {
    std::snprintf(text, sizeof(text), "--:--");
    return;
  }
  std::snprintf(text, sizeof(text), "%02u:%02u",
                static_cast<unsigned>(local.tm_hour),
                static_cast<unsigned>(local.tm_min));
}

bool hasReceiverFix(uint32_t now);

void updateTopHeader(uint32_t now) {
  if (!topClock || static_cast<uint32_t>(now - topHeaderUpdatedAt) < 1000)
    return;
  topHeaderUpdatedAt = now;
  char clock[8];
  formatClock(clock);
  setStatus(topClock, clock);

  const bool fix = hasReceiverFix(now);
  char gpsText[12];
  std::snprintf(gpsText, sizeof(gpsText), LV_SYMBOL_GPS "%u",
                fix ? static_cast<unsigned>(gps.gpsData.satellites) : 0U);
  setStatus(topGps, gpsText);
  setTextColor(topGps, fix ? kAccentBlue : kMuted);

  setStatus(topSd, LV_SYMBOL_SD_CARD);
  setTextColor(topSd, storage.getSdLoaded() ? kAccentBlue : kMuted);

  uint8_t percentage = 0;
  bool charging = false;
  char batteryText[20];
  if (battery.readBatteryStatus(percentage, charging)) {
    const char *symbol = LV_SYMBOL_BATTERY_EMPTY;
    if (percentage >= 90)
      symbol = LV_SYMBOL_BATTERY_FULL;
    else if (percentage >= 70)
      symbol = LV_SYMBOL_BATTERY_3;
    else if (percentage >= 40)
      symbol = LV_SYMBOL_BATTERY_2;
    else if (percentage >= 15)
      symbol = LV_SYMBOL_BATTERY_1;
    std::snprintf(batteryText, sizeof(batteryText), "%s%s%u%%", symbol,
                  charging ? LV_SYMBOL_CHARGE : "",
                  static_cast<unsigned>(percentage));
    setTextColor(topBattery, percentage < 15 ? kWarning : kWhite);
  } else {
    std::snprintf(batteryText, sizeof(batteryText), "%s",
                  LV_SYMBOL_BATTERY_EMPTY);
    setTextColor(topBattery, kMuted);
  }
  setStatus(topBattery, batteryText);
}

void drawTopHeader(lv_obj_t *parent, const char *title) {
  drawBezelArc(parent);
  topClock = labelAt(parent, "--:--", lv_font_montserrat_16, kMuted,
                     kycycle_page_layout::kHeaderClock.x,
                     kycycle_page_layout::kHeaderClock.y,
                     kycycle_page_layout::kHeaderClock.width,
                     kycycle_page_layout::kHeaderClock.height);
  topGps = labelAt(parent, LV_SYMBOL_GPS "0", lv_font_montserrat_16, kMuted,
                   kycycle_page_layout::kHeaderGps.x,
                   kycycle_page_layout::kHeaderGps.y,
                   kycycle_page_layout::kHeaderGps.width,
                   kycycle_page_layout::kHeaderGps.height);
  topSd = labelAt(parent, LV_SYMBOL_SD_CARD, lv_font_montserrat_16, kMuted,
                  kycycle_page_layout::kHeaderSd.x,
                  kycycle_page_layout::kHeaderSd.y,
                  kycycle_page_layout::kHeaderSd.width,
                  kycycle_page_layout::kHeaderSd.height);
  topBattery = labelAt(parent, LV_SYMBOL_BATTERY_EMPTY, lv_font_montserrat_16,
                       kMuted, kycycle_page_layout::kHeaderBattery.x,
                       kycycle_page_layout::kHeaderBattery.y,
                       kycycle_page_layout::kHeaderBattery.width,
                       kycycle_page_layout::kHeaderBattery.height);
  labelAt(parent, title, lv_font_montserrat_24, kWhite,
          kycycle_page_layout::kHeaderTitle.x,
          kycycle_page_layout::kHeaderTitle.y,
          kycycle_page_layout::kHeaderTitle.width,
          kycycle_page_layout::kHeaderTitle.height);
  topHeaderUpdatedAt = millis() - 1000;
  updateTopHeader(millis());
}

void drawRule(lv_obj_t *parent, int x, int y, int width,
              uint32_t color = 0x29343D) {
  lv_obj_t *line = lv_obj_create(parent);
  lv_obj_remove_style_all(line);
  lv_obj_remove_flag(line, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
  lv_obj_set_pos(line, x, y);
  lv_obj_set_size(line, width, 1);
  lv_obj_set_style_bg_color(line, lv_color_hex(color), 0);
  lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
}

lv_obj_t *circleAction(lv_obj_t *parent, const kycycle_page_layout::Rect &rect,
                       const char *icon, const char *caption, Action action,
                       bool primary = false, bool hold = false,
                       int captionX = 0, int captionWidth = 0,
                       int captionY = 0) {
  lv_obj_t *obj = lv_button_create(parent);
  lv_obj_remove_style_all(obj);
  lv_obj_set_pos(obj, rect.x, rect.y);
  lv_obj_set_size(obj, rect.width, rect.height);
  lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(obj, primary ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_color(obj, lv_color_hex(primary ? kAccentBlue : 0x071018), 0);
  lv_obj_set_style_border_width(obj, primary ? 0 : 1, 0);
  lv_obj_set_style_border_color(obj, lv_color_hex(primary ? kAccentBlue : 0x43515E), 0);
  lv_obj_set_style_border_opa(obj, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_opa(obj, primary ? LV_OPA_COVER : LV_OPA_20, LV_STATE_PRESSED);
  lv_obj_set_style_bg_color(obj, lv_color_hex(kAccentBlue), LV_STATE_PRESSED);
  lv_obj_t *glyph = lv_label_create(obj);
  lv_obj_set_style_text_font(glyph, primary ? &lv_font_montserrat_48
                                             : &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(glyph, lv_color_hex(primary ? kWhite : kAccentBlue), 0);
  lv_label_set_text(glyph, icon);
  lv_obj_center(glyph);
  lv_obj_add_event_cb(obj, queueAction,
                      hold ? LV_EVENT_LONG_PRESSED : LV_EVENT_SHORT_CLICKED,
                      reinterpret_cast<void *>(static_cast<uintptr_t>(action)));
  if (caption && caption[0] != '\0') {
    if (captionWidth <= 0)
      captionWidth = rect.width + 24;
    if (captionX == 0)
      captionX = rect.x + rect.width / 2 - captionWidth / 2;
    if (captionY == 0)
      captionY = rect.y + rect.height + 5;
    labelAt(parent, caption, lv_font_montserrat_16, kWhite, captionX,
            captionY, captionWidth, 20);
  }
  return obj;
}

void drawCircleRing(lv_obj_t *parent, const kycycle_page_layout::Rect &rect,
                    uint32_t color, int width) {
  lv_obj_t *ring = lv_obj_create(parent);
  lv_obj_remove_style_all(ring);
  lv_obj_remove_flag(ring, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
  lv_obj_set_pos(ring, rect.x, rect.y);
  lv_obj_set_size(ring, rect.width, rect.height);
  lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(ring, width, 0);
  lv_obj_set_style_border_color(ring, lv_color_hex(color), 0);
  lv_obj_set_style_border_opa(ring, LV_OPA_COVER, 0);
}

bool hasReceiverFix(uint32_t now) {
  const auto &position = gps.presentationSample;
  return position.source == RidePositionSource::HardwareNmea && position.fresh(now);
}

uint32_t epochSeconds() {
  const time_t now = std::time(nullptr);
  return now > 0 ? static_cast<uint32_t>(now) : 0;
}

bool validTrackSample(const gnss_motion::Sample &sample, uint32_t now) {
  if (!sample.locationValid || !sample.speedValid)
    return false;
  if (!std::isfinite(sample.latitude) || !std::isfinite(sample.longitude) ||
      sample.latitude < -90.0 || sample.latitude > 90.0 ||
      sample.longitude < -180.0 || sample.longitude > 180.0 ||
      !std::isfinite(sample.speedKmh) || sample.speedKmh < 0.0F)
    return false;
  if (gnss_motion::elapsedMs(now, sample.capturedAtMs) > Recorder::kMaximumGapMs)
    return false;
  if (haveLastTrackSample &&
      static_cast<int32_t>(sample.capturedAtMs - lastTrackSampleMs) <= 0)
    return false;
  return true;
}

void formatDuration(char (&text)[24], uint32_t activeMs) {
  const unsigned long seconds = activeMs / 1000;
  if (seconds >= 3600)
    std::snprintf(text, sizeof(text), "%lu:%02lu:%02lu", seconds / 3600,
                  seconds / 60 % 60, seconds % 60);
  else
    std::snprintf(text, sizeof(text), "%lu:%02lu", seconds / 60, seconds % 60);
}

ride_telemetry_presenter::ViewModel currentStandaloneRideViewModel() {
  using SessionState = workout_telemetry_protocol::SessionState;
  using PauseOrigin = workout_telemetry_protocol::PauseOrigin;
  ride_telemetry_presenter::ViewModel model{};
  const uint32_t now = millis();
  const auto summary = recorder.summary(now);
  const bool fix = hasReceiverFix(now);
  model.usesWorkout = true;
  model.writerConnected = true;
  model.waitingForFix = !fix;
  model.stale = !fix;
  switch (summary.phase) {
  case Phase::Recording:
    model.sessionState = SessionState::Running;
    break;
  case Phase::Paused:
    model.sessionState = SessionState::Paused;
    model.pauseOrigin = PauseOrigin::Manual;
    break;
  case Phase::AutoPaused:
    model.sessionState = SessionState::Paused;
    model.pauseOrigin = PauseOrigin::Automatic;
    break;
  case Phase::Finished:
    model.sessionState = SessionState::Ended;
    break;
  default:
    model.sessionState = SessionState::Idle;
    break;
  }
  model.speedTenthsKmh = {fix && gps.presentationSample.speedAvailable,
                          gps.presentationSample.speedTenthsKmh};
  if (summary.phase != Phase::Idle) {
    const double distance = std::max(0.0, summary.distanceMeters);
    model.distanceMeters = {true, static_cast<uint32_t>(std::min(
                                      distance, static_cast<double>(UINT32_MAX)))};
    model.elapsedSeconds = {true, summary.activeMs / 1000};
    model.wallElapsedSeconds = {true, summary.wallMs / 1000};
    model.maximumSpeedTenthsKmh = {
        true, static_cast<uint32_t>(
                  std::lround(std::max(0.0, static_cast<double>(
                                                  summary.maximumSpeedMps)) *
                              36.0))};
    if (summary.activeMs > 0) {
      const uint64_t scaled =
          static_cast<uint64_t>(distance) * 36000ULL;
      const uint64_t average = scaled / summary.activeMs;
      model.averageSpeedTenthsKmh = {
          true, static_cast<uint32_t>(std::min<uint64_t>(average, UINT32_MAX))};
    } else {
      model.averageSpeedTenthsKmh = {true, 0};
    }
  }
  if (fix && gps.gpsData.altitudeAvailable)
    model.altitudeMeters = {true, gps.gpsData.altitude};
  if (kycycle_course::course.active()) {
    model.hasActiveNavigation = true;
    model.routeRemainingMeters = {
        fix, kycycle_course::course.guidance().remainingMeters};
  }
  return model;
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



void setReadiness(lv_obj_t *obj, const char *text, uint32_t color) {
  if (!obj)
    return;
  setValue(obj, text);
  lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
}




















void formatMilesValue(char (&text)[16], double meters) {
  const unsigned long tenths = std::lround(meters / 160.9344);
  std::snprintf(text, sizeof(text), "%lu.%lu", tenths / 10, tenths % 10);
}

using RideStatsWidget = screen_configuration_protocol::RideStatsWidget;
using RideStatsLayout = screen_configuration_protocol::RideStatsLayout;

constexpr RideStatsWidget kEditableWidgets[] = {
    RideStatsWidget::Empty,
    RideStatsWidget::Speed,
    RideStatsWidget::HeartRate,
    RideStatsWidget::HeartRateZone,
    RideStatsWidget::Distance,
    RideStatsWidget::MovingTime,
    RideStatsWidget::ElapsedTime,
    RideStatsWidget::Altitude,
    RideStatsWidget::RouteRemaining,
    RideStatsWidget::Power,
    RideStatsWidget::Cadence,
    RideStatsWidget::AverageSpeed,
    RideStatsWidget::MaximumSpeed,
    RideStatsWidget::Calories,
    RideStatsWidget::AverageHeartRate,
    RideStatsWidget::SmartMetric1,
    RideStatsWidget::SmartMetric2,
};
constexpr size_t kEditableWidgetCount =
    sizeof(kEditableWidgets) / sizeof(kEditableWidgets[0]);

RideStatsLayout kycycleRideStatsLayout() {
  RideStatsLayout layout{};
  layout.slots = {
      RideStatsWidget::Speed,
      RideStatsWidget::AverageSpeed,
      RideStatsWidget::MaximumSpeed,
      RideStatsWidget::Distance,
      RideStatsWidget::MovingTime,
      RideStatsWidget::Altitude,
      RideStatsWidget::RouteRemaining,
  };
  return layout;
}



screen_configuration_protocol::ScreenInstance *
findRideStatsInstance(screen_configuration_protocol::Document &document) {
  for (uint8_t i = 0; i < document.instanceCount; ++i) {
    if (document.instances[i].type ==
        screen_configuration_protocol::ScreenType::RideStats)
      return &document.instances[i];
  }
  return nullptr;
}

const screen_configuration_protocol::ScreenInstance *
findRideStatsInstance(
    const screen_configuration_protocol::Document &document) {
  for (uint8_t i = 0; i < document.instanceCount; ++i) {
    if (document.instances[i].type ==
        screen_configuration_protocol::ScreenType::RideStats)
      return &document.instances[i];
  }
  return nullptr;
}

bool commitRideStatsDocument(
    const screen_configuration_protocol::Document &document) {
  if (!screen_configuration::isReady())
    return false;
  static std::array<uint8_t, screen_configuration_protocol::MAX_DOCUMENT_BYTES>
      buffer{};
  const size_t length =
      screen_configuration_protocol::encodeDocument(document, buffer.data(),
                                                    buffer.size());
  if (length == 0)
    return false;
  static uint32_t requestID = 0x4B590001;
  const uint32_t request = requestID++;
  const auto outcome = screen_configuration::commit(
      request, screen_configuration::activeSnapshot().revision, buffer.data(),
      length);
  return outcome.result == screen_configuration::CommitResult::Applied;
}

const RideStatsLayout &standaloneRideStatsLayout() {
  static const RideStatsLayout fallback = kycycleRideStatsLayout();
  if (!screen_configuration::isReady())
    return fallback;
  const auto *instance = findRideStatsInstance(
      screen_configuration::activeSnapshot().document);
  return instance ? instance->rideStatsLayout : fallback;
}

bool ensureStandaloneRideStatsLayout() {
  if (!screen_configuration::isReady())
    return false;
  screen_configuration_protocol::Document document =
      screen_configuration::activeSnapshot().document;
  auto *instance = findRideStatsInstance(document);
  if (!instance)
    return false;
  const RideStatsLayout factory{};
  if (instance->rideStatsLayout.slots != factory.slots)
    return true;
  instance->rideStatsLayout = kycycleRideStatsLayout();
  return commitRideStatsDocument(document);
}

bool cycleStandaloneRideStatsSlot(size_t slotIndex) {
  if (!screen_configuration::isReady() || slotIndex >= 7)
    return false;
  screen_configuration_protocol::Document document =
      screen_configuration::activeSnapshot().document;
  auto *instance = findRideStatsInstance(document);
  if (!instance)
    return false;
  const RideStatsWidget current = instance->rideStatsLayout.slots[slotIndex];
  size_t nextIndex = 0;
  for (size_t i = 0; i < kEditableWidgetCount; ++i) {
    if (kEditableWidgets[i] == current) {
      nextIndex = (i + 1) % kEditableWidgetCount;
      break;
    }
  }
  instance->rideStatsLayout.slots[slotIndex] = kEditableWidgets[nextIndex];
  return commitRideStatsDocument(document);
}

void historyRow(const History::Entry &entry, size_t index, int y) {
  lv_obj_t *obj = lv_button_create(screen);
  lv_obj_remove_style_all(obj);
  lv_obj_set_pos(obj, 70, y);
  lv_obj_set_size(obj, 326, 58);
  lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_opa(obj, LV_OPA_20, LV_STATE_PRESSED);
  lv_obj_set_style_bg_color(obj, lv_color_hex(kAccentBlue), LV_STATE_PRESSED);
  lv_obj_add_event_cb(obj, queueHistory, LV_EVENT_SHORT_CLICKED,
                      reinterpret_cast<void *>(static_cast<uintptr_t>(index)));
  labelAt(obj, LV_SYMBOL_FILE, lv_font_montserrat_24, kAccentBlue,
          8, 15, 32, 28);
  char title[40];
  std::snprintf(title, sizeof(title), i18n::tr(i18n::Text::KycycleRideNumber),
                static_cast<unsigned long>(entry.id));
  labelAt(obj, title, lv_font_montserrat_18, kWhite, 48, 8, 160, 22,
          LV_TEXT_ALIGN_LEFT);
  char timeText[24], miles[16], metrics[56];
  formatDuration(timeText, entry.activeMs);
  formatMilesValue(miles, entry.distanceMeters);
  std::snprintf(metrics, sizeof(metrics), "%s  %s mi", timeText, miles);
  labelAt(obj, metrics, lv_font_montserrat_16, kMuted, 48, 31, 220, 20,
          LV_TEXT_ALIGN_LEFT);
  labelAt(obj, LV_SYMBOL_RIGHT, lv_font_montserrat_16, kMuted,
          292, 18, 20, 22);
  drawRule(screen, 82, y + 57, 300);
}

void routeButton(const char *text, size_t index, int y) {
  lv_obj_t *obj = lv_button_create(screen);
  lv_obj_remove_style_all(obj);
  lv_obj_set_pos(obj, 70, y);
  lv_obj_set_size(obj, 326, 54);
  lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_opa(obj, LV_OPA_20, LV_STATE_PRESSED);
  lv_obj_set_style_bg_color(obj, lv_color_hex(kAccentBlue), LV_STATE_PRESSED);
  labelAt(obj, LV_SYMBOL_GPS, lv_font_montserrat_24, kAccentBlue,
          8, 13, 32, 28);
      lv_obj_t *routeName =
          labelAt(obj, text, lv_font_montserrat_18, kWhite, 48, 12, 238, 28,
                  LV_TEXT_ALIGN_LEFT);
      lv_label_set_long_mode(routeName, LV_LABEL_LONG_DOT);
      labelAt(obj, LV_SYMBOL_RIGHT, lv_font_montserrat_16, kMuted,
          292, 16, 20, 22);
  lv_obj_add_event_cb(obj, queueRoute, LV_EVENT_SHORT_CLICKED,
                      reinterpret_cast<void *>(static_cast<uintptr_t>(index)));
  drawRule(screen, 82, y + 53, 300);
}

void addRouteDirectory(const char *directory) {
  DIR *dir = opendir(directory);
  if (!dir)
    return;
  while (routeFileCount < kRouteFileCapacity) {
    struct dirent *entry = readdir(dir);
    if (!entry)
      break;
    const char *filename = entry->d_name;
    if (filename[0] == '.')
      continue;
    const size_t length = std::strlen(filename);
    if (length <= 4 || strcasecmp(filename + length - 4, ".gpx") != 0)
      continue;
    auto &route = routeFiles[routeFileCount];
    std::snprintf(route.path, sizeof(route.path), "%s/%s", directory, filename);
    const size_t stemLength = length - 4 < sizeof(route.name) - 1
                                  ? length - 4
                                  : sizeof(route.name) - 1;
    std::memcpy(route.name, filename, stemLength);
    route.name[stemLength] = '\0';
    ++routeFileCount;
  }
  closedir(dir);
}

void scanRoutes() {
  routeFileCount = 0;
  routePageIndex = 0;
  if (!storage.getSdLoaded())
    return;
  addRouteDirectory("/sdcard/kycycle/routes");
  addRouteDirectory("/sdcard");
  std::sort(routeFiles, routeFiles + routeFileCount,
            [](const RouteFileEntry &left, const RouteFileEntry &right) {
              return std::strcmp(left.name, right.name) < 0;
            });
}

bool selectRoute(size_t index) {
  if (index >= routeFileCount)
    return false;
  FILE *file = storage.open(routeFiles[index].path, "r");
  if (!file)
    return false;
  const bool loaded = kycycle_course::course.loadGpx(file, routeFiles[index].name);
  storage.close(file);
  static uint8_t encoded[8 + (kycycle_course::kMaxRoutePoints - 1) * 4];
  size_t length = 0;
  if (!loaded || !kycycle_course::course.encode(encoded, sizeof(encoded), length) ||
      !routeOverlay.parseRouteData(encoded, length)) {
    kycycle_course::course.clear();
    routeOverlay.clear();
    return false;
  }
  return true;
}

void updatePreRide(uint32_t now) {
  const bool fix = hasReceiverFix(now);
  if (readyGps) {
    char text[12];
    if (fix)
      std::snprintf(text, sizeof(text), "%u",
                    static_cast<unsigned>(gps.gpsData.satellites));
    else
      std::snprintf(text, sizeof(text), "--");
    setReadiness(readyGps, text, fix ? kWhite : kMuted);
    setTextColor(readinessIcons[0], fix ? kAccentBlue : kMuted);
  }
  if (readyStorage) {
    char text[24];
    uint64_t freeBytes = 0;
    if (!storage.getSdLoaded()) {
      setReadiness(readyStorage, i18n::tr(i18n::Text::MapNoSdCard), kMuted);
      setTextColor(readinessIcons[1], kMuted);
    } else {
      if (storage.tryRemovableSdFreeBytes(freeBytes))
        std::snprintf(text, sizeof(text), "%.1f GB",
                      static_cast<double>(freeBytes) / (1024.0 * 1024.0 * 1024.0));
      else
        std::snprintf(text, sizeof(text), "%s", LV_SYMBOL_OK);
      setReadiness(readyStorage, text, kWhite);
      setTextColor(readinessIcons[1], kAccentBlue);
    }
  }
  if (readyCourse) {
    const bool selected = kycycle_course::course.active();
    setReadiness(readyCourse, selected ? kycycle_course::course.name()
                                       : i18n::tr(i18n::Text::ElevationNoRoute),
                 selected ? kWhite : kMuted);
    setTextColor(readinessIcons[2], selected ? kAccentBlue : kMuted);
  }
  if (readyBattery) {
    uint8_t percentage = 0;
    bool charging = false;
    char text[24];
    if (battery.readBatteryStatus(percentage, charging)) {
      std::snprintf(text, sizeof(text), "%u%%%s",
                    static_cast<unsigned>(percentage),
                    charging ? LV_SYMBOL_CHARGE : "");
      setReadiness(readyBattery, text, kWhite);
      setTextColor(readinessIcons[3], percentage < 15 ? kWarning : kWhite);
    } else {
      setReadiness(readyBattery, "--", kMuted);
      setTextColor(readinessIcons[3], kMuted);
    }
  }
}

void updateSpeed(lv_obj_t *obj, uint32_t now) {
  const auto &position = gps.presentationSample;
  if (!hasReceiverFix(now) || !position.speedAvailable) {
    setStatus(obj, "--");
    return;
  }
  const bool imperial = ride_telemetry_presenter::usesImperialUnits();
  const double speed = imperial ? position.speedTenthsKmh / 16.09344
                                : position.speedTenthsKmh / 10.0;
  char text[16];
  std::snprintf(text, sizeof(text), "%.0f", speed);
  setValue(obj, text);
  setValue(hudUnit, imperial ? "mph" : "km/h");
}

void formatMiles(char (&text)[24], double meters) {
  const unsigned long tenths = std::lround(meters / 160.9344);
  std::snprintf(text, sizeof(text), "%lu.%lu mi", tenths / 10, tenths % 10);
}

lv_obj_t *hudSurface(lv_obj_t *parent) {
  lv_obj_t *obj = lv_obj_create(parent);
  lv_obj_remove_style_all(obj);
  lv_obj_remove_flag(obj, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
  return obj;
}

void createRideHud(lv_obj_t *parent) {
  rideHud = hudSurface(parent);
  lv_obj_set_size(rideHud, lv_pct(100), lv_pct(100));
  sidebar = hudSurface(rideHud);
  lv_obj_set_size(sidebar, lv_pct(100), lv_pct(100));

  turnArrow = lv_image_create(sidebar);
  lv_image_set_src(turnArrow, &navup);
  lv_image_set_scale(turnArrow, 102);
  lv_obj_set_style_image_recolor(turnArrow, lv_color_hex(kAccentBlue), 0);
  lv_obj_set_style_image_recolor_opa(turnArrow, LV_OPA_COVER, 0);
  lv_obj_set_pos(turnArrow, 355, 137);
  turnDistance = labelAt(sidebar, "", lv_font_montserrat_16, kAccentBlue,
                         324, 184, 112, 24);
  hudSpeed = labelAt(sidebar, "--", lv_font_montserrat_38, kWhite,
                     154, 323, 142, 48);
  hudUnit = labelAt(sidebar, "mph", lv_font_montserrat_16, kMuted,
                    295, 345, 58, 24, LV_TEXT_ALIGN_LEFT);
  remaining = labelAt(sidebar, "", lv_font_montserrat_16, kWhite,
                      143, 372, 180, 22);
  recordDot = hudSurface(rideHud);
  lv_obj_set_size(recordDot, 10, 10);
  lv_obj_set_pos(recordDot, 381, 106);
  lv_obj_set_style_radius(recordDot, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(recordDot, LV_OPA_COVER, 0);
  mapWarning = labelAt(rideHud, "", lv_font_montserrat_16, kWarning,
                       90, 160, 286, 24);
  zoomHint = labelAt(rideHud, "", lv_font_montserrat_16, kWhite,
                     80, 396, 306, 22);
  setVisible(zoomHint, false);
}

void updateRideHud(uint32_t now) {
  const Phase phase = recorder.phase();
  const bool paused = phase == Phase::Paused || phase == Phase::AutoPaused;
  const lv_color_t dotColor = lv_color_hex(paused ? kWarning : 0xFF504F);
  if (!lv_color_eq(lv_obj_get_style_bg_color(recordDot, 0), dotColor))
    lv_obj_set_style_bg_color(recordDot, dotColor, 0);
  const bool hasFix = hasReceiverFix(now);
  const auto &localCourse = kycycle_course::course;
  const auto &guidance = localCourse.guidance();
  const bool localActive = localCourse.active();
  const bool localNavigating = localActive && guidance.state != kycycle_course::Guidance::State::Inactive;
  const char *warning = nullptr;
  if (phase == Phase::Paused)
    warning = hasFix ? i18n::tr(i18n::Text::RideStatusPaused)
                     : i18n::tr(i18n::Text::KycyclePausedNoGps);
  else if (phase == Phase::AutoPaused)
    warning = hasFix ? i18n::tr(i18n::Text::RideStatusAutoPaused)
                     : i18n::tr(i18n::Text::KycycleAutoPausedNoGps);
  else if (!hasFix)
    warning = i18n::tr(i18n::Text::RideStatusGpsStale);
  else if (localNavigating && guidance.state == kycycle_course::Guidance::State::OffCourse)
    warning = i18n::tr(i18n::Text::KycycleOffCourse);
  else if (localNavigating && guidance.state == kycycle_course::Guidance::State::Arrived)
    warning = i18n::tr(i18n::Text::KycycleArrived);
  setVisible(mapWarning, warning != nullptr);
  if (warning)
    setStatus(mapWarning, warning);
  if (now - zoomHintAt >= 900)
    setVisible(zoomHint, false);
  if (!sidebarVisible)
    return;

  updateSpeed(hudSpeed, now);
  const bool phoneTurn = hasCurrentNavigationData();
  const bool localTurn = hasFix && localNavigating &&
                         guidance.state == kycycle_course::Guidance::State::OnCourse &&
                         guidance.turnIcon != 0;
  const bool hasTurn = phoneTurn || localTurn;
  uint8_t turnIcon = 0;
  uint32_t turnMeters = 0;
  if (phoneTurn) {
    const auto turn = getCurrentNavigationData();
    turnIcon = turn.iconID;
    turnMeters = turn.distance;
  } else if (localTurn) {
    turnIcon = guidance.turnIcon;
    turnMeters = guidance.turnDistanceMeters;
  }
  setVisible(turnArrow, hasTurn);
  setVisible(turnDistance, hasTurn);
  if (hasTurn) {
    int16_t angle = 0;
    switch (turnIcon) {
    case 2: angle = 2700; break;
    case 3: angle = 900; break;
    case 4: angle = 1800; break;
    default: break;
    }
    if (lv_image_get_rotation(turnArrow) != angle)
      lv_image_set_rotation(turnArrow, angle);
    char text[24];
    if (turnMeters < 160)
      std::snprintf(text, sizeof(text), "%ld ft", std::lround(turnMeters * 3.28084));
    else
      formatMiles(text, turnMeters);
    setValue(turnDistance, text);
  }

  const bool localRemaining = localNavigating;
  const bool phoneRemaining = phoneTurn && gps.gpsData.hasRouteRemaining;
  const bool hasRemaining = localRemaining || phoneRemaining;
  setVisible(remaining, hasRemaining);
  if (hasRemaining) {
    char text[24];
    formatMiles(text, localRemaining ? static_cast<double>(guidance.remainingMeters)
                                     : static_cast<double>(gps.gpsData.routeRemaining));
    setValue(remaining, text);
  }
  setValue(hudUnit, ride_telemetry_presenter::usesImperialUnits() ? "mph" : "km/h");
}

bool hasHistoryOlder();
bool hasHistoryNewer();

void drawTrackPreview(lv_obj_t *parent,
                      const kycycle_page_layout::Rect &routeRect,
                      const kycycle_page_layout::Rect &elevationRect) {
  if (historyPreview.count < 2) {
    labelAt(parent, LV_SYMBOL_FILE, lv_font_montserrat_24, kMuted,
            routeRect.x, routeRect.y + 16, 34, 30);
    labelAt(parent, i18n::tr(i18n::Text::KycycleNoRouteTrace),
            lv_font_montserrat_16, kMuted, routeRect.x + 42,
            routeRect.y + 20, routeRect.width - 42, routeRect.height - 20,
            LV_TEXT_ALIGN_LEFT);
    labelAt(parent, i18n::tr(i18n::Text::KycycleElevationNotRecorded),
            lv_font_montserrat_16, kMuted, elevationRect.x,
            elevationRect.y + 12, elevationRect.width, elevationRect.height);
    return;
  }

  static std::array<lv_point_precise_t, TrackPreview::kCapacity> routePoints{};
  static std::array<lv_point_precise_t, TrackPreview::kCapacity> elevationPoints{};
  const int32_t routeInset = 8;
  for (size_t index = 0; index < historyPreview.count; ++index) {
    const auto &point = historyPreview.points[index];
    routePoints[index] = {
        routeRect.x + routeInset +
            static_cast<int32_t>(point.x * (routeRect.width - 2 * routeInset)),
        routeRect.y + routeInset +
            static_cast<int32_t>((1.0F - point.y) *
                                 (routeRect.height - 2 * routeInset))};
  }
  lv_obj_t *routeLine = lv_line_create(parent);
  lv_obj_remove_style_all(routeLine);
  lv_obj_set_pos(routeLine, 0, 0);
  lv_obj_set_size(routeLine, kycycle_page_layout::kDiameter,
                  kycycle_page_layout::kDiameter);
  lv_line_set_points(routeLine, routePoints.data(),
                     static_cast<uint32_t>(historyPreview.count));
  lv_obj_set_style_line_color(routeLine, lv_color_hex(kAccentBlue), 0);
  lv_obj_set_style_line_width(routeLine, 3, 0);
  lv_obj_set_style_line_rounded(routeLine, true, 0);
  lv_obj_clear_flag(routeLine, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));

  auto marker = [&](const lv_point_precise_t &point, bool finish) {
    lv_obj_t *dot = lv_obj_create(parent);
    lv_obj_remove_style_all(dot);
    lv_obj_remove_flag(dot, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_size(dot, finish ? 12 : 10, finish ? 12 : 10);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(dot, finish ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(finish ? kAccentBlue : kWhite), 0);
    lv_obj_set_style_border_width(dot, finish ? 0 : 2, 0);
    lv_obj_set_style_border_color(dot, lv_color_hex(kWhite), 0);
    lv_obj_set_pos(dot, point.x - lv_obj_get_width(dot) / 2,
                   point.y - lv_obj_get_height(dot) / 2);
  };
  marker(routePoints.front(), false);
  marker(routePoints[historyPreview.count - 1], true);

  drawRule(parent, elevationRect.x, elevationRect.y - 5,
           elevationRect.width);
  labelAt(parent, i18n::tr(i18n::Text::KycycleElevationTitle),
          lv_font_montserrat_16, kMuted, elevationRect.x,
          elevationRect.y - 24, 104, 20, LV_TEXT_ALIGN_LEFT);
  if (!historyPreview.hasElevation) {
    labelAt(parent, i18n::tr(i18n::Text::KycycleNotRecorded),
            lv_font_montserrat_16, kMuted, elevationRect.x,
            elevationRect.y + 14, elevationRect.width,
            elevationRect.height);
    return;
  }

  char range[48];
  std::snprintf(range, sizeof(range), "%.0f-%.0f m",
                static_cast<double>(historyPreview.minimumElevationMeters),
                static_cast<double>(historyPreview.maximumElevationMeters));
  labelAt(parent, range, lv_font_montserrat_16, kMuted,
          elevationRect.right() - 126, elevationRect.y - 24, 126, 20,
          LV_TEXT_ALIGN_RIGHT);

  size_t elevationCount = 0;
  const float span = historyPreview.maximumElevationMeters -
                     historyPreview.minimumElevationMeters;
  for (size_t index = 0; index < historyPreview.count; ++index) {
    const auto &point = historyPreview.points[index];
    if (!point.altitudeAvailable)
      continue;
    const float normalized = span > 0.01F
                                 ? (point.altitudeMeters -
                                    historyPreview.minimumElevationMeters) /
                                       span
                                 : 0.5F;
    elevationPoints[elevationCount++] = {
        elevationRect.x + static_cast<int32_t>(
                              index * (elevationRect.width - 2) /
                              (historyPreview.count - 1)),
        elevationRect.y + elevationRect.height - 2 -
            static_cast<int32_t>(normalized * (elevationRect.height - 4))};
  }
  if (elevationCount < 2)
    return;
  lv_obj_t *elevationLine = lv_line_create(parent);
  lv_obj_remove_style_all(elevationLine);
  lv_obj_set_pos(elevationLine, 0, 0);
  lv_obj_set_size(elevationLine, kycycle_page_layout::kDiameter,
                  kycycle_page_layout::kDiameter);
  lv_line_set_points(elevationLine, elevationPoints.data(),
                     static_cast<uint32_t>(elevationCount));
  lv_obj_set_style_line_color(elevationLine, lv_color_hex(kAccentBlue), 0);
  lv_obj_set_style_line_width(elevationLine, 2, 0);
  lv_obj_set_style_line_rounded(elevationLine, true, 0);
  lv_obj_clear_flag(elevationLine, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
}

void drawInlineValue(lv_obj_t *parent, const kycycle_page_layout::Rect &rect,
                     const char *value, const char *unit) {
  const char *displayValue = value && value[0] ? value : "--";
  const char *displayUnit = unit ? unit : "";
  const lv_font_t *font = &lv_font_montserrat_32;
  int32_t numberWidth = lv_text_get_width(
      displayValue, static_cast<uint32_t>(std::strlen(displayValue)), font, 0);
  const int32_t unitWidth = displayUnit[0]
                                ? lv_text_get_width(
                                      displayUnit,
                                      static_cast<uint32_t>(std::strlen(displayUnit)),
                                      &lv_font_montserrat_18, 0)
                                : 0;
  constexpr int32_t kGap = 8;
  if (numberWidth + (unitWidth ? kGap + unitWidth : 0) > rect.width) {
    font = &lv_font_montserrat_24;
    numberWidth = lv_text_get_width(
        displayValue, static_cast<uint32_t>(std::strlen(displayValue)), font, 0);
  }
  const int32_t total = numberWidth + (unitWidth ? kGap + unitWidth : 0);
  const int32_t left = rect.x + (rect.width - total) / 2;
  labelAt(parent, displayValue, *font, kWhite, left, rect.y,
          numberWidth + 2, rect.height, LV_TEXT_ALIGN_LEFT);
  if (unitWidth) {
    labelAt(parent, displayUnit, lv_font_montserrat_18, kMuted,
            left + numberWidth + kGap, rect.y + rect.height - 22,
            unitWidth + 2, 22, LV_TEXT_ALIGN_LEFT);
  }
}

void drawRideDetail(bool saved, const char *notice) {
  if (historyDetailResult != History::Result::Found) {
    drawTopHeader(screen, i18n::tr(saved ? i18n::Text::KycycleRideSavedTitle
                                         : i18n::Text::KycycleRideDetailTitle));
    labelAt(screen, i18n::tr(i18n::Text::KycycleRideUnavailable),
            lv_font_montserrat_24, kWhite, 80, 188, 306, 32);
    circleAction(screen, kycycle_page_layout::kDetailBackButton,
                 LV_SYMBOL_LEFT, i18n::tr(i18n::Text::KycycleBack),
                 Action::HistoryBack, false, false,
                 kycycle_page_layout::kDetailBackLabel.x,
                 kycycle_page_layout::kDetailBackLabel.width,
                 kycycle_page_layout::kDetailBackLabel.y);
    return;
  }
  char title[40];
  std::snprintf(title, sizeof(title), i18n::tr(i18n::Text::KycycleRideNumber),
                static_cast<unsigned long>(historyEntry.id));
  drawTopHeader(screen, saved ? i18n::tr(i18n::Text::KycycleRideSavedTitle)
                              : title);
  if (notice)
    labelAt(screen, notice, lv_font_montserrat_16, kWarning,
            92, 108, 282, 20);
  drawTrackPreview(screen, kycycle_page_layout::kDetailRoutePlot,
                   kycycle_page_layout::kDetailElevationPlot);

  char timeText[24], miles[16], speedText[64];
  formatDuration(timeText, historyEntry.activeMs);
  formatMilesValue(miles, historyEntry.distanceMeters);
  const double elapsedSeconds = historyEntry.activeMs / 1000.0;
  const double averageMps = elapsedSeconds > 0.0
                                ? historyEntry.distanceMeters / elapsedSeconds
                                : 0.0;
  const bool imperial = ride_telemetry_presenter::usesImperialUnits();
  const double speedFactor = imperial ? 2.236936 : 3.6;
  const char *speedUnit = imperial ? "mph" : "km/h";
  const double maximumSpeed = historyEntry.maximumSpeedMps * speedFactor;
  if (maximumSpeed > 0.0)
    std::snprintf(speedText, sizeof(speedText),
                  i18n::tr(i18n::Text::KycycleAverageMaximum),
                  averageMps * speedFactor, maximumSpeed, speedUnit);
  else
    std::snprintf(speedText, sizeof(speedText),
                  i18n::tr(i18n::Text::KycycleAverageOnly),
                  averageMps * speedFactor, speedUnit);
  i18n::localizeNumber(speedText);

  labelAt(screen, i18n::tr(i18n::Text::RideMovingTime),
          lv_font_montserrat_16, kMuted, 92, 278, 126, 20);
  labelAt(screen, timeText, lv_font_montserrat_24, kWhite, 92, 299, 126, 30);
  labelAt(screen, i18n::tr(i18n::Text::RideDistance),
          lv_font_montserrat_16, kMuted, 248, 278, 126, 20);
  labelAt(screen, miles, lv_font_montserrat_24, kWhite, 248, 299, 126, 30);
  labelAt(screen, speedText, lv_font_montserrat_16, kWhite,
          kycycle_page_layout::kDetailAverageMaximum.x,
          kycycle_page_layout::kDetailAverageMaximum.y,
          kycycle_page_layout::kDetailAverageMaximum.width,
          kycycle_page_layout::kDetailAverageMaximum.height);

  if (saved) {
    const kycycle_page_layout::Rect exportButton{113, 366, 40, 40};
    const kycycle_page_layout::Rect historyButton{213, 366, 40, 40};
    const kycycle_page_layout::Rect homeButton{313, 366, 40, 40};
    circleAction(screen, exportButton, LV_SYMBOL_FILE, nullptr, Action::Export);
    circleAction(screen, historyButton, LV_SYMBOL_LIST, nullptr,
                 Action::SummaryHistory);
    circleAction(screen, homeButton, LV_SYMBOL_HOME, nullptr, Action::Home);
  } else {
    circleAction(screen, kycycle_page_layout::kDetailExportButton,
                 LV_SYMBOL_FILE, i18n::tr(i18n::Text::KycycleExport),
                 Action::Export, false, false,
                 kycycle_page_layout::kDetailExportLabel.x,
                 kycycle_page_layout::kDetailExportLabel.width,
                 kycycle_page_layout::kDetailExportLabel.y);
    circleAction(screen, kycycle_page_layout::kDetailBackButton,
                 LV_SYMBOL_LEFT, i18n::tr(i18n::Text::KycycleBack),
                 Action::HistoryBack, false, false,
                 kycycle_page_layout::kDetailBackLabel.x,
                 kycycle_page_layout::kDetailBackLabel.width,
                 kycycle_page_layout::kDetailBackLabel.y);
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
  topClock = nullptr;
  topGps = nullptr;
  topSd = nullptr;
  topBattery = nullptr;
  readyGps = nullptr;
  readyStorage = nullptr;
  readyCourse = nullptr;
  readyBattery = nullptr;
  readinessIcons.fill(nullptr);

  isMainScreen = false;
  if (lv_screen_active() != screen)
    lv_screen_load(screen);

  switch (page) {
  case Page::Home: {
    drawTopHeader(screen, i18n::tr(i18n::Text::KycycleHomeTitle));
    drawCircleRing(screen, {128, 128, 210, 210}, 0x1D2D3A, 1);
    drawCircleRing(screen, {148, 148, 170, 170}, 0x2B3E4C, 1);
    const bool active = rideInProgress();
    circleAction(screen, {189, 189, 88, 88},
                 active ? LV_SYMBOL_GPS : LV_SYMBOL_PLAY,
                 active ? nullptr : i18n::tr(i18n::Text::RideDetectionStartRide),
                 Action::Ride, true, false, 170, 126, 284);
    if (kycycle_course::course.active()) {
      labelAt(screen, LV_SYMBOL_FILE, lv_font_montserrat_24, kAccentBlue,
              76, 338, 28, 24);
      lv_obj_t *routeName =
          labelAt(screen, kycycle_course::course.name(), lv_font_montserrat_18,
                  kWhite, 112, 338, 280, 24, LV_TEXT_ALIGN_LEFT);
      lv_label_set_long_mode(routeName, LV_LABEL_LONG_DOT);
    } else if (historyListResult == History::Result::Found &&
               historyListCount > 0) {
      char summary[64];
      char miles[16];
      formatMilesValue(miles, historyList[0].distanceMeters);
      std::snprintf(summary, sizeof(summary),
                    LV_SYMBOL_FILE "  %s mi  /  %lu min", miles,
                    static_cast<unsigned long>(historyList[0].activeMs / 60000));
      labelAt(screen, summary, lv_font_montserrat_18, kWhite,
              74, 338, 318, 24);
    } else {
      labelAt(screen, LV_SYMBOL_GPS, lv_font_montserrat_24, kMuted,
              76, 329, 34, 30);
      labelAt(screen, i18n::tr(i18n::Text::ElevationNoRoute),
              lv_font_montserrat_16, kMuted, 118, 333, 274, 24,
              LV_TEXT_ALIGN_LEFT);
    }
    if (recoveredNotice) {
      char recovery[40];
      std::snprintf(recovery, sizeof(recovery),
                    i18n::tr(i18n::Text::KycycleRideRecovered),
                    static_cast<unsigned long>(recoveredRideId));
      labelAt(screen, recovery, lv_font_montserrat_16, kWarning,
              100, 108, 266, 20);
    }
    circleAction(screen, {115, 367, 34, 34}, LV_SYMBOL_LIST, nullptr,
                 Action::History);
    circleAction(screen, {317, 367, 34, 34}, LV_SYMBOL_SETTINGS, nullptr,
                 Action::Settings);
    return;
  }
  case Page::Controls: {
    drawTopHeader(screen, i18n::tr(i18n::Text::KycycleControlsTitle));
    controlsShownPhase = recorder.phase();
    const bool paused = recorder.phase() == Phase::Paused ||
                        recorder.phase() == Phase::AutoPaused;
    lv_obj_t *recordDotView = lv_obj_create(screen);
    lv_obj_remove_style_all(recordDotView);
    lv_obj_remove_flag(recordDotView, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_size(recordDotView, 9, 9);
    lv_obj_set_style_radius(recordDotView, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(recordDotView, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(recordDotView,
                              lv_color_hex(paused ? kWarning : 0xFF504F), 0);
    lv_obj_align(recordDotView, LV_ALIGN_TOP_MID, 0, 112);
    if (notice)
      labelAt(screen, notice, lv_font_montserrat_16, kWarning,
              90, 131, 286, 20);

    circleAction(screen, {102, 164, 62, 62}, LV_SYMBOL_LIST, nullptr,
                 Action::ToggleSidebar);
    circleAction(screen, {302, 164, 62, 62}, LV_SYMBOL_GPS,
                 courseUp ? i18n::tr(i18n::Text::KycycleHeadingUp)
                          : i18n::tr(i18n::Text::KycycleNorthUp),
                 Action::ToggleOrientation, false, false, 276, 114, 233);

    circleAction(screen, {191, 282, 84, 84},
                 paused ? LV_SYMBOL_PLAY : LV_SYMBOL_PAUSE, nullptr,
                 paused ? Action::Resume : Action::Pause, true, false,
                 176, 114, 371);
    if (recorder.phase() == Phase::Paused)
      circleAction(screen, {115, 366, 36, 36}, LV_SYMBOL_SAVE, nullptr,
                   Action::Save, false, true);
    else
      circleAction(screen, {115, 366, 36, 36}, LV_SYMBOL_HOME, nullptr,
                   Action::Home);
    circleAction(screen, {315, 366, 36, 36}, LV_SYMBOL_GPS, nullptr,
                 Action::Map);
    return;
  }
  case Page::RideData: {
    ensureStandaloneRideStatsLayout();
    lv_obj_t *telemetry = lv_obj_create(screen);
    lv_obj_remove_style_all(telemetry);
    lv_obj_set_size(telemetry, TFT_WIDTH, TFT_HEIGHT);
    lv_obj_set_pos(telemetry, 0, 0);
    lv_obj_clear_flag(
        telemetry, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE |
                                              LV_OBJ_FLAG_CLICKABLE));
    lv_obj_add_flag(telemetry, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_style_bg_color(telemetry, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(telemetry, LV_OPA_COVER, 0);
    rideTelemetryScr(telemetry);
    updateRideTelemetryEvent(nullptr);
    const bool paused = recorder.phase() == Phase::Paused ||
                        recorder.phase() == Phase::AutoPaused;
    circleAction(screen, kycycle_page_layout::kLivePauseButton,
                 paused ? LV_SYMBOL_PLAY : LV_SYMBOL_PAUSE, nullptr,
                 paused ? Action::Resume : Action::Pause);
    circleAction(screen, kycycle_page_layout::kLiveMapButton, LV_SYMBOL_GPS,
                 nullptr, Action::Map);
    return;
  }
  case Page::Ride: {
    drawTopHeader(screen, i18n::tr(i18n::Text::KycyclePreflightTitle));
    auto addStatusRow = [&](std::size_t index, const char *icon, int y,
                            lv_obj_t **value) {
      readinessIcons[index] =
          labelAt(screen, icon, lv_font_montserrat_24, kMuted,
                  91, y + 5, 34, 30);
      const auto valueRect =
          index == 2 ? kycycle_page_layout::kPreflightRouteValue
                     : kycycle_page_layout::Rect{138, y + 5, 222, 24};
      *value = labelAt(screen, "", lv_font_montserrat_16, kWhite,
                       valueRect.x, valueRect.y, valueRect.width,
                       valueRect.height, LV_TEXT_ALIGN_LEFT);
    };
    addStatusRow(0, LV_SYMBOL_GPS, 127, &readyGps);
    addStatusRow(1, LV_SYMBOL_SD_CARD, 179, &readyStorage);
    addStatusRow(2, LV_SYMBOL_FILE, 231, &readyCourse);
    addStatusRow(3, LV_SYMBOL_BATTERY_FULL, 283, &readyBattery);
    circleAction(screen, kycycle_page_layout::kPreflightRouteEdit,
                 LV_SYMBOL_EDIT, nullptr, Action::Routes);
    if (notice)
      labelAt(screen, notice, lv_font_montserrat_16, kWarning,
              104, 108, 258, 20);
    circleAction(screen, {190, 331, 86, 86}, LV_SYMBOL_PLAY,
                 i18n::tr(i18n::Text::RideDetectionStartRide),
                 Action::Start, true, false, 174, 118, 422);
    circleAction(screen, {120, 366, 36, 36}, LV_SYMBOL_HOME, nullptr,
                 Action::Home);
    updatePreRide(millis());
    return;
  }
  case Page::DataFields: {
    drawTopHeader(screen, i18n::tr(i18n::Text::KycycleRideDataTitle));
    char pageText[24];
    std::snprintf(pageText, sizeof(pageText), "%u/3",
                  static_cast<unsigned>(dataPageIndex + 1));
    labelAt(screen, notice ? notice : pageText, lv_font_montserrat_16,
            notice ? kWarning : kMuted, 120, 110, 226, 20);
    const auto &layout = standaloneRideStatsLayout();
    const auto model = currentStandaloneRideViewModel();
    const size_t slotA = 1 + static_cast<size_t>(dataPageIndex) * 2;
    const size_t slotB = slotA + 1;
    const auto first = ride_stats_widget::make(layout.slots[slotA], model);
    const auto second = ride_stats_widget::make(layout.slots[slotB], model);
    labelAt(screen, first.title[0] ? first.title : "",
            lv_font_montserrat_16, kMuted, 96, 151, 214, 22,
            LV_TEXT_ALIGN_LEFT);
    drawInlineValue(screen, kycycle_page_layout::kRideDataPrimaryValue,
                    first.kind == ride_stats_widget::PresentationKind::Empty
                        ? "--"
                        : first.value.data(),
                    first.unit);
    circleAction(screen, kycycle_page_layout::kRideDataPrimaryEdit,
                 LV_SYMBOL_EDIT, nullptr, Action::CycleMetricLeft);

    labelAt(screen, second.title[0] ? second.title : "",
            lv_font_montserrat_16, kMuted, 96, 270, 214, 22,
            LV_TEXT_ALIGN_LEFT);
    drawInlineValue(screen, kycycle_page_layout::kRideDataSecondaryValue,
                    second.kind == ride_stats_widget::PresentationKind::Empty
                        ? "--"
                        : second.value.data(),
                    second.unit);
    circleAction(screen, kycycle_page_layout::kRideDataSecondaryEdit,
                 LV_SYMBOL_EDIT, nullptr, Action::CycleMetricRight);

    circleAction(screen, kycycle_page_layout::kRideDataNext, LV_SYMBOL_RIGHT,
                 nullptr, Action::DataFieldsNext);
    circleAction(screen, kycycle_page_layout::kRideDataDone, LV_SYMBOL_OK,
                 nullptr, Action::DataFieldsBack);
    return;
  }
  case Page::Routes: {
    drawTopHeader(screen, i18n::tr(i18n::Text::KycycleRoutesTitle));
    const char *selected = kycycle_course::course.active()
                               ? kycycle_course::course.name()
                               : i18n::tr(i18n::Text::ElevationNoRoute);
    labelAt(screen, notice ? notice : selected, lv_font_montserrat_16,
            notice ? kWarning : kMuted, 90, 107, 286, 20);
    if (!storage.getSdLoaded() || routeFileCount == 0) {
      labelAt(screen, !storage.getSdLoaded() ? LV_SYMBOL_SD_CARD : LV_SYMBOL_FILE,
              lv_font_montserrat_38, kMuted, 195, 178, 76, 54);
      labelAt(screen, !storage.getSdLoaded()
                          ? i18n::tr(i18n::Text::MapNoSdCard)
                          : i18n::tr(i18n::Text::ElevationNoRoute),
              lv_font_montserrat_24, kWhite, 90, 242, 286, 28);
      labelAt(screen, !storage.getSdLoaded()
                          ? i18n::tr(i18n::Text::MapInsertSdHint)
                          : i18n::tr(i18n::Text::KycycleAddGpxRoutes),
              lv_font_montserrat_14, kMuted, 90, 274, 286, 20);
      circleAction(screen, {190, 346, 86, 86}, LV_SYMBOL_LEFT,
                   i18n::tr(i18n::Text::KycycleBack),
                   Action::Ride, true, false, 180, 106, 419);
      return;
    }
    const size_t rows = std::min(kRouteFileRows, routeFileCount - routePageIndex);
    for (size_t i = 0; i < rows; ++i)
      routeButton(routeFiles[routePageIndex + i].name, routePageIndex + i,
                  128 + static_cast<int>(i) * 60);
    if (routePageIndex > 0)
      circleAction(screen, {118, 347, 40, 40}, LV_SYMBOL_LEFT, nullptr,
                   Action::RouteOlder);
    circleAction(screen, {213, 347, 40, 40}, LV_SYMBOL_HOME, nullptr,
                 Action::Ride);
    if (routePageIndex + kRouteFileRows < routeFileCount)
      circleAction(screen, {308, 347, 40, 40}, LV_SYMBOL_RIGHT, nullptr,
                   Action::RouteNewer);
    return;
  }
  case Page::History: {
    drawTopHeader(screen, i18n::tr(i18n::Text::KycycleHistoryTitle));
    if (historyListResult != History::Result::Found || historyListCount == 0) {
      labelAt(screen, LV_SYMBOL_FILE, lv_font_montserrat_38, kMuted,
              195, 175, 76, 54);
      labelAt(screen, historyListResult == History::Result::Empty
                          ? i18n::tr(i18n::Text::KycycleNoSavedRides)
                          : i18n::tr(i18n::Text::KycycleHistoryUnavailable),
              lv_font_montserrat_24, kWhite, 82, 238, 302, 28);
      labelAt(screen, storage.getSdLoaded()
                          ? i18n::tr(i18n::Text::KycycleCompletedRides)
                          : i18n::tr(i18n::Text::KycycleInsertMicroSd),
              lv_font_montserrat_16, kMuted, 82, 270, 302, 20);
      circleAction(screen, {213, 347, 40, 40}, LV_SYMBOL_HOME, nullptr,
                   Action::Home);
    } else {
      for (size_t i = 0; i < historyListCount; ++i)
        historyRow(historyList[i], i, 126 + static_cast<int>(i) * 62);
      if (hasHistoryOlder())
        circleAction(screen, {118, 347, 40, 40}, LV_SYMBOL_LEFT, nullptr,
                     Action::HistoryOlder);
      circleAction(screen, {213, 347, 40, 40}, LV_SYMBOL_HOME, nullptr,
                   Action::Home);
      if (hasHistoryNewer())
        circleAction(screen, {308, 347, 40, 40}, LV_SYMBOL_RIGHT, nullptr,
                     Action::HistoryNewer);
    }
    return;
  }
  case Page::HistoryDetail:
    drawRideDetail(false, notice);
    return;
  case Page::Settings: {
    drawTopHeader(screen, i18n::tr(i18n::Text::KycycleSettingsTitle));
    const uint8_t brightness = displayPowerManager.savedBrightnessPercent();
    drawCircleRing(screen, {143, 143, 180, 180}, 0x2B3E4C, 2);
    drawCircleRing(screen, {160, 160, 146, 146}, 0x17232D, 1);
    constexpr double kPi = 3.14159265358979323846;
    const double angle = (-90.0 + 360.0 * brightness / 100.0) * kPi / 180.0;
    lv_obj_t *indicator = lv_obj_create(screen);
    lv_obj_remove_style_all(indicator);
    lv_obj_remove_flag(indicator, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_size(indicator, 12, 12);
    lv_obj_set_style_radius(indicator, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(indicator, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(indicator, lv_color_hex(kAccentBlue), 0);
    lv_obj_set_pos(indicator,
                   233 + static_cast<int>(std::lround(88.0 * std::cos(angle))) - 6,
                   233 + static_cast<int>(std::lround(88.0 * std::sin(angle))) - 6);
    char text[8];
    std::snprintf(text, sizeof(text), "%u%%", static_cast<unsigned>(brightness));
    labelAt(screen, i18n::tr(i18n::Text::KycycleBrightness),
            lv_font_montserrat_16, kMuted, 150, 202, 166, 20);
    labelAt(screen, text, lv_font_montserrat_48, kWhite, 150, 223, 166, 54);
    if (notice)
      labelAt(screen, notice, lv_font_montserrat_16, kWarning, 102, 110, 262, 20);
    circleAction(screen, {107, 326, 42, 42}, LV_SYMBOL_MINUS, nullptr,
                 Action::Darker);
    circleAction(screen, {317, 326, 42, 42}, LV_SYMBOL_PLUS, nullptr,
                 Action::Brighter);
    circleAction(screen, {115, 372, 44, 44}, LV_SYMBOL_HOME, nullptr,
                 Action::Home);
    circleAction(screen, {211, 372, 44, 44}, LV_SYMBOL_LIST, nullptr,
                 Action::DataFields);
    return;
  }
  case Page::Summary:
    drawRideDetail(true, notice);
    return;
  case Page::FreeMap:
    drawTopHeader(screen, i18n::tr(i18n::Text::KycycleMapTitle));
    labelAt(screen, LV_SYMBOL_GPS, lv_font_montserrat_48, kAccentBlue,
            193, 184, 80, 66);
    circleAction(screen, {190, 334, 86, 86}, LV_SYMBOL_HOME, nullptr,
                 Action::Home, true);
    return;
  case Page::Navigation:
    return;
  }
}

void showMap(Page destination) {
  page = destination;
  loadMainScreen();
  setVisible(notifyBarIcons, false);
  setVisible(notifyBarHour, false);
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

  if (!mapHeader) {
    mapHeader = hudSurface(lv_screen_active());
    lv_obj_set_size(mapHeader, lv_pct(100), lv_pct(100));
  } else {
    lv_obj_clean(mapHeader);
  }
  drawTopHeader(mapHeader,
                i18n::tr(destination == Page::FreeMap
                             ? i18n::Text::KycycleMapTitle
                             : i18n::Text::KycycleLiveRideTitle));
  lv_obj_move_foreground(mapHeader);

  if (destination == Page::FreeMap) {
    if (!mapPageIndicator) {
      mapPageIndicator = hudSurface(lv_screen_active());
      lv_obj_set_size(mapPageIndicator, lv_pct(100), lv_pct(100));
    } else {
      lv_obj_clean(mapPageIndicator);
    }
    drawPageDots(mapPageIndicator, Page::FreeMap, 410);
    lv_obj_clear_flag(mapPageIndicator, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(mapPageIndicator);
  } else if (mapPageIndicator) {
    lv_obj_add_flag(mapPageIndicator, LV_OBJ_FLAG_HIDDEN);
  }
}

void loadHistoryNewest() {
  historyListCount = 0;
  historyListResult = History::Result::Empty;
  if (!storage.getSdLoaded())
    return;
  History::Entry entry;
  auto result = history.read(History::Direction::Newest, 0, entry);
  if (result != History::Result::Found) {
    historyListResult = result;
    return;
  }
  while (historyListCount < kHistoryRows) {
    historyList[historyListCount++] = entry;
    History::Entry older;
    if (history.read(History::Direction::Older, entry.id, older) != History::Result::Found)
      break;
    entry = older;
  }
  historyListResult = History::Result::Found;
}

void loadHistoryOlder() {
  if (historyListCount == 0)
    return;
  History::Entry next;
  uint32_t anchor = historyList[historyListCount - 1].id;
  History::Entry page[kHistoryRows];
  size_t count = 0;
  while (count < kHistoryRows &&
         history.read(History::Direction::Older, anchor, next) == History::Result::Found) {
    page[count++] = next;
    anchor = next.id;
  }
  if (count == 0)
    return;
  for (size_t i = 0; i < count; ++i)
    historyList[i] = page[i];
  historyListCount = count;
}

void loadHistoryNewer() {
  if (historyListCount == 0)
    return;
  History::Entry next;
  uint32_t anchor = historyList[0].id;
  History::Entry page[kHistoryRows];
  size_t count = 0;
  while (count < kHistoryRows &&
         history.read(History::Direction::Newer, anchor, next) == History::Result::Found) {
    page[count++] = next;
    anchor = next.id;
  }
  if (count == 0)
    return;
  for (size_t i = 0; i < count; ++i)
    historyList[i] = page[count - 1 - i];
  historyListCount = count;
}

bool hasHistoryOlder() {
  if (historyListCount == 0)
    return false;
  History::Entry entry;
  return history.read(History::Direction::Older, historyList[historyListCount - 1].id, entry) ==
         History::Result::Found;
}

bool hasHistoryNewer() {
  if (historyListCount == 0)
    return false;
  History::Entry entry;
  return history.read(History::Direction::Newer, historyList[0].id, entry) ==
         History::Result::Found;
}

void openHistoryDetail() {
  if (pendingHistoryIndex >= historyListCount)
    return;
  History::Entry entry;
  const auto result = history.readById(historyList[pendingHistoryIndex].id, entry);
  historyDetailResult = result;
  historyEntry = result == History::Result::Found ? entry : History::Entry{};
  historyPreview = {};
  if (result == History::Result::Found)
    history.preview(entry.id, historyPreview);
  page = Page::HistoryDetail;
}

void apply(Action action, uint32_t now) {
  switch (action) {
  case Action::Home: page = Page::Home; break;
  case Action::History:
    loadHistoryNewest();
    page = Page::History;
    break;
  case Action::Settings: page = Page::Settings; break;
  case Action::Ride:
    if (rideInProgress()) {
      showMap(Page::Navigation);
      return;
    }
    page = Page::Ride;
    break;
  case Action::Controls: page = Page::Controls; break;
  case Action::RideData: page = Page::RideData; break;
  case Action::DataFields: page = Page::DataFields; break;
  case Action::DataFieldsBack: page = Page::Settings; break;
  case Action::DataFieldsNext:
    dataPageIndex = static_cast<uint8_t>((dataPageIndex + 1) % 3);
    render();
    return;
  case Action::CycleMetricLeft:
  case Action::CycleMetricRight: {
    const size_t slot =
        1 + static_cast<size_t>(dataPageIndex) * 2 +
        (action == Action::CycleMetricRight ? 1 : 0);
    const bool saved = cycleStandaloneRideStatsSlot(slot);
    render(i18n::tr(saved ? i18n::Text::KycycleSaved
                          : i18n::Text::KycycleSaveFailed));
    return;
  }
  case Action::Routes:
    if (rideInProgress())
      return;
    scanRoutes();
    page = Page::Routes;
    break;
  case Action::SelectRoute:
    if (!selectRoute(pendingRouteIndex)) {
      render(i18n::tr(i18n::Text::KycycleCouldNotLoadGpx));
      return;
    }
    page = Page::Ride;
    break;
  case Action::RouteOlder:
    if (routePageIndex >= kRouteFileRows)
      routePageIndex -= kRouteFileRows;
    break;
  case Action::RouteNewer:
    if (routePageIndex + kRouteFileRows < routeFileCount)
      routePageIndex += kRouteFileRows;
    break;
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
      loadHistoryNewest();
    if (page == Page::FreeMap && !rideInProgress()) {
      showMap(page);
      return;
    }
    break;
  }
  case Action::Map: showMap(Page::Navigation); return;
  case Action::Start:
    if (!storage.getSdLoaded() || !history.prepare() ||
        !history.beginTrack(now, epochSeconds())) {
      render(i18n::tr(i18n::Text::KycycleWritableSdRequired));
      return;
    }
    if (kycycle_course::course.active())
      kycycle_course::course.resetGuidance();
    recorder.start(now);
    history.writeTrackSummary(recorder.summary(now));
    haveLastTrackSample = false;
    lastTrackSampleMs = 0;
    recoveredNotice = false;
    showMap(Page::Navigation);
    return;
  case Action::Pause:
    if (recorder.pause(now))
      history.writeTrackSummary(recorder.summary(now));
    break;
  case Action::Resume:
    if (recorder.start(now))
      history.writeTrackSummary(recorder.summary(now));
    showMap(Page::Navigation);
    return;
  case Action::Save: {
    if (recorder.phase() != Phase::Paused)
      return;
    uint32_t savedId = 0;
    const auto finalSummary = recorder.summary(now);
    if (!storage.getSdLoaded() || !history.finishTrack(finalSummary, savedId)) {
      render(i18n::tr(i18n::Text::KycycleSaveRetry));
      return;
    }
    recorder.finish(now);
    recorder.resetFinished();
    haveLastTrackSample = false;
    History::Entry savedEntry;
    historyDetailResult = history.readById(savedId, savedEntry);
    if (historyDetailResult == History::Result::Found) {
      historyEntry = savedEntry;
    } else {
      historyEntry = {savedId, finalSummary.activeMs,
                      static_cast<uint32_t>(std::lround(finalSummary.distanceMeters)),
                      finalSummary.wallMs, finalSummary.maximumSpeedMps, 0};
      historyDetailResult = History::Result::Found;
    }
    historyPreview = {};
    if (historyDetailResult == History::Result::Found)
      history.preview(savedId, historyPreview);
    page = Page::Summary;
    break;
  }
  case Action::SelectHistory: openHistoryDetail(); break;
  case Action::HistoryOlder: loadHistoryOlder(); break;
  case Action::HistoryNewer: loadHistoryNewer(); break;
  case Action::HistoryBack: page = Page::History; break;
  case Action::SummaryHistory:
    loadHistoryNewest();
    page = Page::History;
    break;
  case Action::Export:
    if (historyDetailResult == History::Result::Found &&
        history.exportRide(historyEntry.id)) {
      render(i18n::tr(i18n::Text::KycycleExported));
      return;
    }
    render(i18n::tr(i18n::Text::KycycleExportFailed));
    return;
  case Action::Darker:
  case Action::Brighter:
    if (!displayPowerManager.requestUserBrightness(displayPowerManager.savedBrightnessPercent() +
                                                   (action == Action::Darker ? -10 : 10))) {
      render(i18n::tr(i18n::Text::KycycleBrightnessSaveFailed));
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
  setRideViewModelProvider(currentStandaloneRideViewModel);
  ensureStandaloneRideStatsLayout();
  if (storage.getSdLoaded() && history.recover(epochSeconds(), recoveredRideId))
    recoveredNotice = true;
  loadHistoryNewest();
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
  updateTopHeader(now);
  gnss_motion::Sample sample;
  for (size_t i = 0; i < kQueueSize && xQueueReceive(samples, &sample, 0) == pdTRUE; ++i) {
    const bool active = recorder.phase() == Phase::Recording ||
                        recorder.phase() == Phase::Paused ||
                        recorder.phase() == Phase::AutoPaused;
    const uint32_t nowMs = millis();
    recorder.observe(sample, nowMs);
    if (active && validTrackSample(sample, nowMs)) {
      const kycycle_ride::TrackPoint point{
          sample.capturedAtMs, sample.latitude, sample.longitude,
          sample.speedKmh / 3.6F, sample.altitudeMeters, sample.altitudeValid};
      if (history.appendTrackPoint(point, recorder.summary(nowMs))) {
        lastTrackSampleMs = sample.capturedAtMs;
        haveLastTrackSample = true;
      }
    }
  }
  recorder.tick(millis());
  if (kycycle_course::course.active()) {
    const auto &position = gps.presentationSample;
    kycycle_course::course.update(gps.gpsData.latitude, gps.gpsData.longitude,
                                  hasReceiverFix(now),
                                  position.speedAvailable ? position.speedTenthsKmh / 36.0 : 0.0,
                                  position.speedAvailable, now);
  }
  if (lv_screen_active() == waitingScreen) {
    pending = Action::None;
    return;
  }
  if (pending != Action::None) {
    const Action action = pending;
    pending = Action::None;
    apply(action, now);
  }
  if (page == Page::Controls && controlsShownPhase != recorder.phase())
    render();
  if (now - lastRideRefresh >= 250) {
    lastRideRefresh = now;
    if (page == Page::Ride)
      updatePreRide(now);
    else if (page == Page::RideData)
      updateRideTelemetryEvent(nullptr);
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
