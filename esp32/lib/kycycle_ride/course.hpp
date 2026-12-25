// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Standalone GPX course loading and geometry-based guidance. Kept independent
// of LVGL, Arduino and BLE so the parser and route logic can be host-tested.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace kycycle_course {

struct Point {
  int32_t lat = 0;
  int32_t lon = 0;
};

constexpr size_t kMaxRoutePoints = 256;
constexpr size_t kMaxRawPoints = 2048;

struct Guidance {
  enum class State : uint8_t { Inactive, OnCourse, OffCourse, Arrived };
  State state = State::Inactive;
  uint8_t turnIcon = 0; // 0 none, 2 left, 3 right, 4 u-turn
  uint32_t turnDistanceMeters = 0;
  uint32_t remainingMeters = 0;
  double crossTrackMeters = 0.0;
};

class Course {
public:
  bool loadGpx(FILE *file, const char *displayName = nullptr);
  void clear();
  void resetGuidance();

  bool active() const { return count_ >= 2; }
  const char *name() const { return name_; }
  size_t count() const { return count_; }
  const Point *points() const { return points_.data(); }

  // Encode in the existing BLE 2A6F compressed-geometry format:
  // [start lat:i32][start lon:i32][delta lat:i16][delta lon:i16]...
  bool encode(uint8_t *out, size_t capacity, size_t &length) const;

  Guidance update(double lat, double lon, bool fixValid, double speedMps,
                  bool speedValid, uint32_t nowMs);
  const Guidance &guidance() const { return guidance_; }

private:
  struct Maneuver {
    double progressMeters = 0.0;
    uint8_t icon = 0;
    double angleDegrees = 0.0;
  };

  std::array<Point, kMaxRoutePoints> points_{};
  size_t count_ = 0;
  char name_[64]{};
  std::array<double, kMaxRoutePoints> cumulative_{};
  std::array<double, kMaxRoutePoints - 1> segmentLength_{};
  std::array<Maneuver, kMaxRoutePoints> maneuvers_{};
  size_t maneuverCount_ = 0;
  double totalMeters_ = 0.0;
  double progressMeters_ = 0.0;
  uint32_t lastUpdateMs_ = 0;
  bool progressInitialized_ = false;
  bool offCourseTimerActive_ = false;
  uint32_t offCourseSinceMs_ = 0;
  Guidance guidance_{};

  static double metersBetween(Point a, Point b);
  static double bearingBetween(Point a, Point b);
  static std::vector<Point> simplifyDouglasPeucker(const std::vector<Point> &input,
                                                   double toleranceMeters,
                                                   double cosRefLat);
  static std::vector<Point> densify(const std::vector<Point> &input);
  bool loadFinal(const std::vector<Point> &points, const char *displayName);
  void rebuildMetrics();
  void refreshGuidance(uint32_t nowMs);
  void findNearest(double lat, double lon, double speedMps, bool speedValid,
                   uint32_t nowMs, size_t &segment, double &crossTrack,
                   double &candidateProgress) const;
};

inline Course course;

namespace detail {
inline bool equalIgnoreCase(char a, char b) {
  if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
  if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
  return a == b;
}
inline bool equalsIgnoreCaseN(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; ++i)
    if (!equalIgnoreCase(a[i], b[i]))
      return false;
  return true;
}
inline bool endsWithIgnoreCase(const char *start, size_t length, const char *suffix) {
  const size_t suffixLength = std::strlen(suffix);
  return length >= suffixLength &&
         equalsIgnoreCaseN(start + length - suffixLength, suffix, suffixLength);
}
inline bool isSpace(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}
inline bool readAttribute(const char *tag, const char *name, double &value) {
  const size_t nameLength = std::strlen(name);
  for (const char *p = tag; *p; ++p) {
    if (p != tag && !isSpace(p[-1]))
      continue;
    const char *q = p;
    while (*q && ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                  (*q >= '0' && *q <= '9') || *q == '_' || *q == ':' || *q == '-'))
      ++q;
    if (static_cast<size_t>(q - p) != nameLength ||
        !equalsIgnoreCaseN(p, name, nameLength))
      continue;
    while (isSpace(*q)) ++q;
    if (*q != '=') continue;
    ++q;
    while (isSpace(*q)) ++q;
    const char quote = *q;
    if (quote != '"' && quote != '\'') continue;
    ++q;
    const char *end = std::strchr(q, quote);
    if (!end) continue;
    const size_t length = static_cast<size_t>(end - q);
    if (length == 0 || length >= 40) continue;
    char buffer[40];
    std::memcpy(buffer, q, length);
    buffer[length] = '\0';
    char *tail = nullptr;
    const double parsed = std::strtod(buffer, &tail);
    if (!tail || *tail != '\0' || !std::isfinite(parsed))
      return false;
    value = parsed;
    return true;
  }
  return false;
}
} // namespace detail

inline bool Course::loadGpx(FILE *file, const char *displayName) {
  if (!file)
    return false;

  std::vector<Point> current;
  std::vector<Point> best;
  current.reserve(512);
  best.reserve(512);

  auto appendPoint = [&](Point point) {
    if (!current.empty() && current.back().lat == point.lat &&
        current.back().lon == point.lon)
      return;
    if (current.size() >= kMaxRawPoints) {
      size_t out = 0;
      for (size_t i = 0; i < current.size(); i += 2)
        current[out++] = current[i];
      current.resize(out);
    }
    current.push_back(point);
  };
  auto finishSegment = [&]() {
    if (current.size() > best.size())
      best = current;
    current.clear();
  };

  bool invalid = false;
  char tag[384];
  size_t tagLength = 0;
  bool inTag = false;
  char chunk[256];
  size_t read = 0;
  while ((read = std::fread(chunk, 1, sizeof(chunk), file)) != 0) {
    for (size_t i = 0; i < read; ++i) {
      const char c = chunk[i];
      if (!inTag) {
        if (c == '<') {
          inTag = true;
          tagLength = 0;
        }
        continue;
      }
      if (c == '>') {
        inTag = false;
        if (tagLength < sizeof(tag)) {
          tag[tagLength] = '\0';
          if (tag[0] == '?' || tag[0] == '!') {
            // XML declaration, comments and doctypes are ignored.
          } else {
            const char *p = tag;
            bool closing = false;
            if (*p == '/') {
              closing = true;
              ++p;
            }
            const char *name = p;
            while (*p && !detail::isSpace(*p) && *p != '/')
              ++p;
            const size_t nameLength = static_cast<size_t>(p - name);
            const bool isSegment = detail::endsWithIgnoreCase(name, nameLength, "trkseg") ||
                                   detail::endsWithIgnoreCase(name, nameLength, "rte");
            const bool isPoint = detail::endsWithIgnoreCase(name, nameLength, "trkpt") ||
                                 detail::endsWithIgnoreCase(name, nameLength, "rtept");
            if (isSegment) {
              if (closing || !current.empty())
                finishSegment();
            } else if (!closing && isPoint) {
              double lat = 0.0, lon = 0.0;
              if (!detail::readAttribute(tag, "lat", lat) ||
                  !detail::readAttribute(tag, "lon", lon)) {
                invalid = true;
              } else {
                const int32_t ilat = static_cast<int32_t>(std::llround(lat * 1000000.0));
                const int32_t ilon = static_cast<int32_t>(std::llround(lon * 1000000.0));
                if (ilat < -90000000 || ilat > 90000000 ||
                    ilon < -180000000 || ilon > 180000000) {
                  invalid = true;
                } else {
                  appendPoint({ilat, ilon});
                }
              }
            }
          }
        }
        tagLength = 0;
      } else if (tagLength + 1 < sizeof(tag)) {
        tag[tagLength++] = c;
      }
    }
  }
  if (std::ferror(file))
    return false;
  finishSegment();
  if (invalid || best.size() < 2)
    return false;

  std::vector<Point> cleaned;
  cleaned.reserve(best.size());
  for (const auto &point : best) {
    if (!cleaned.empty() &&
        std::abs(point.lat - cleaned.back().lat) <= 1 &&
        std::abs(point.lon - cleaned.back().lon) <= 1)
      continue;
    cleaned.push_back(point);
  }
  if (cleaned.size() < 2)
    return false;

  const double refLat = cleaned.front().lat / 1000000.0;
  const double cosRef = std::max(0.01, std::cos(refLat * 3.14159265358979323846 / 180.0));
  std::vector<Point> simplified;
  if (cleaned.size() <= kMaxRoutePoints) {
    simplified = cleaned;
  } else {
    double low = 0.0;
    double high = 2.0;
    while (high < 200000.0 &&
           simplifyDouglasPeucker(cleaned, high, cosRef).size() > kMaxRoutePoints)
      high *= 2.0;
    for (int iteration = 0; iteration < 14; ++iteration) {
      const double middle = (low + high) * 0.5;
      if (simplifyDouglasPeucker(cleaned, middle, cosRef).size() > kMaxRoutePoints)
        low = middle;
      else
        high = middle;
    }
    simplified = simplifyDouglasPeucker(cleaned, high, cosRef);
  }
  std::vector<Point> finalPoints = densify(simplified);
  if (finalPoints.size() > kMaxRoutePoints)
    return false;
  return loadFinal(finalPoints, displayName);
}

inline double Course::metersBetween(Point a, Point b) {
  const double midLat = (a.lat + b.lat) * 0.5 / 1000000.0;
  const double cosLat = std::cos(midLat * 3.14159265358979323846 / 180.0);
  const double dx = (b.lon - a.lon) / 1000000.0 * 111320.0 * cosLat;
  const double dy = (b.lat - a.lat) / 1000000.0 * 110540.0;
  return std::sqrt(dx * dx + dy * dy);
}

inline double Course::bearingBetween(Point a, Point b) {
  const double midLat = (a.lat + b.lat) * 0.5 / 1000000.0;
  const double cosLat = std::cos(midLat * 3.14159265358979323846 / 180.0);
  const double east = (b.lon - a.lon) / 1000000.0 * cosLat;
  const double north = (b.lat - a.lat) / 1000000.0;
  double heading = std::atan2(east, north) * 180.0 / 3.14159265358979323846;
  if (heading < 0.0) heading += 360.0;
  return heading;
}

inline std::vector<Point> Course::simplifyDouglasPeucker(
    const std::vector<Point> &input, double toleranceMeters, double cosRefLat) {
  if (input.size() <= 2)
    return input;
  const size_t n = input.size();
  std::vector<uint8_t> keep(n, 0);
  keep[0] = keep[n - 1] = 1;
  struct Range { size_t first, last; };
  std::vector<Range> stack;
  stack.reserve(64);
  stack.push_back({0, n - 1});
  const double cosLat = cosRefLat;
  while (!stack.empty()) {
    const Range range = stack.back();
    stack.pop_back();
    if (range.last <= range.first + 1)
      continue;
    const Point a = input[range.first];
    const Point b = input[range.last];
    const double ax = a.lon / 1000000.0 * 111320.0 * cosLat;
    const double ay = a.lat / 1000000.0 * 110540.0;
    const double bx = b.lon / 1000000.0 * 111320.0 * cosLat;
    const double by = b.lat / 1000000.0 * 110540.0;
    const double sx = bx - ax;
    const double sy = by - ay;
    const double lengthSquared = sx * sx + sy * sy;
    double maxDistanceSquared = -1.0;
    size_t pivot = range.first;
    for (size_t i = range.first + 1; i < range.last; ++i) {
      const double px = input[i].lon / 1000000.0 * 111320.0 * cosLat;
      const double py = input[i].lat / 1000000.0 * 110540.0;
      double t = 0.0;
      if (lengthSquared > 0.0)
        t = std::max(0.0, std::min(1.0, ((px - ax) * sx + (py - ay) * sy) / lengthSquared));
      const double dx = px - (ax + t * sx);
      const double dy = py - (ay + t * sy);
      const double distanceSquared = dx * dx + dy * dy;
      if (distanceSquared > maxDistanceSquared) {
        maxDistanceSquared = distanceSquared;
        pivot = i;
      }
    }
    if (pivot != range.first &&
        maxDistanceSquared > toleranceMeters * toleranceMeters) {
      keep[pivot] = 1;
      stack.push_back({range.first, pivot});
      stack.push_back({pivot, range.last});
    }
  }
  std::vector<Point> result;
  result.reserve(n);
  for (size_t i = 0; i < n; ++i)
    if (keep[i])
      result.push_back(input[i]);
  return result;
}

inline std::vector<Point> Course::densify(const std::vector<Point> &input) {
  std::vector<Point> result;
  if (input.empty())
    return result;
  result.reserve(input.size());
  for (size_t i = 0; i < input.size(); ++i) {
    result.push_back(input[i]);
    if (i + 1 >= input.size())
      break;
    const Point a = input[i];
    const Point b = input[i + 1];
    const int64_t dLat = static_cast<int64_t>(b.lat) - a.lat;
    const int64_t dLon = static_cast<int64_t>(b.lon) - a.lon;
    const int64_t maxDelta = std::max(std::llabs(dLat), std::llabs(dLon));
    const int64_t steps = std::max<int64_t>(1, (maxDelta + 31999) / 32000);
    for (int64_t step = 1; step < steps; ++step)
      result.push_back({static_cast<int32_t>(a.lat + dLat * step / steps),
                        static_cast<int32_t>(a.lon + dLon * step / steps)});
  }
  return result;
}

inline bool Course::loadFinal(const std::vector<Point> &points, const char *displayName) {
  if (points.size() < 2 || points.size() > kMaxRoutePoints)
    return false;
  count_ = points.size();
  for (size_t i = 0; i < count_; ++i)
    points_[i] = points[i];
  if (displayName && *displayName) {
    std::strncpy(name_, displayName, sizeof(name_) - 1);
    name_[sizeof(name_) - 1] = '\0';
  } else {
    name_[0] = '\0';
  }
  rebuildMetrics();
  resetGuidance();
  return true;
}

inline void Course::rebuildMetrics() {
  maneuverCount_ = 0;
  if (count_ < 2) {
    totalMeters_ = 0.0;
    return;
  }
  cumulative_[0] = 0.0;
  for (size_t i = 0; i + 1 < count_; ++i) {
    segmentLength_[i] = metersBetween(points_[i], points_[i + 1]);
    cumulative_[i + 1] = cumulative_[i] + segmentLength_[i];
  }
  totalMeters_ = cumulative_[count_ - 1];
  for (size_t i = 1; i + 1 < count_; ++i) {
    const double incoming = bearingBetween(points_[i - 1], points_[i]);
    const double outgoing = bearingBetween(points_[i], points_[i + 1]);
    double delta = outgoing - incoming;
    while (delta > 180.0) delta -= 360.0;
    while (delta < -180.0) delta += 360.0;
    if (std::fabs(delta) < 25.0)
      continue;
    uint8_t icon = delta < 0.0 ? 2 : 3;
    if (std::fabs(delta) >= 150.0)
      icon = 4;
    const Maneuver next{cumulative_[i], icon, delta};
    if (maneuverCount_ > 0 &&
        next.progressMeters - maneuvers_[maneuverCount_ - 1].progressMeters < 15.0) {
      if (std::fabs(next.angleDegrees) >= std::fabs(maneuvers_[maneuverCount_ - 1].angleDegrees))
        maneuvers_[maneuverCount_ - 1] = next;
      continue;
    }
    if (maneuverCount_ < maneuvers_.size())
      maneuvers_[maneuverCount_++] = next;
  }
}

inline void Course::clear() {
  count_ = 0;
  name_[0] = '\0';
  totalMeters_ = 0.0;
  progressMeters_ = 0.0;
  progressInitialized_ = false;
  offCourseTimerActive_ = false;
  lastUpdateMs_ = 0;
  maneuverCount_ = 0;
  guidance_ = Guidance{};
}

inline void Course::resetGuidance() {
  progressMeters_ = 0.0;
  progressInitialized_ = false;
  offCourseTimerActive_ = false;
  lastUpdateMs_ = 0;
  guidance_ = Guidance{};
  guidance_.state = count_ >= 2 ? Guidance::State::OnCourse : Guidance::State::Inactive;
  guidance_.remainingMeters = static_cast<uint32_t>(std::max(0.0, totalMeters_));
  refreshGuidance(0);
}

inline void Course::refreshGuidance(uint32_t) {
  guidance_.remainingMeters =
      static_cast<uint32_t>(std::max(0.0, totalMeters_ - progressMeters_));
  guidance_.turnIcon = 0;
  guidance_.turnDistanceMeters = 0;
  if (guidance_.state != Guidance::State::OnCourse)
    return;
  for (size_t i = 0; i < maneuverCount_; ++i) {
    if (maneuvers_[i].progressMeters > progressMeters_ + 5.0) {
      guidance_.turnIcon = maneuvers_[i].icon;
      guidance_.turnDistanceMeters = static_cast<uint32_t>(
          std::max(0.0, maneuvers_[i].progressMeters - progressMeters_));
      return;
    }
  }
}

inline void Course::findNearest(double lat, double lon, double speedMps, bool speedValid,
                                uint32_t nowMs, size_t &segment, double &crossTrack,
                                double &candidateProgress) const {
  segment = 0;
  crossTrack = std::numeric_limits<double>::infinity();
  candidateProgress = 0.0;
  if (count_ < 2)
    return;
  const double cosLat = std::max(0.01, std::cos(lat * 3.14159265358979323846 / 180.0));
  const double dt = progressInitialized_ && lastUpdateMs_ != 0 && nowMs >= lastUpdateMs_
                        ? std::min(3.0, (nowMs - lastUpdateMs_) / 1000.0)
                        : 0.0;
  const double expected = progressMeters_ +
                          (progressInitialized_ && speedValid ? std::max(0.0, speedMps) * dt : 0.0);
  double bestScore = std::numeric_limits<double>::infinity();
  for (size_t i = 0; i + 1 < count_; ++i) {
    const double ax = (points_[i].lon - points_[0].lon) / 1000000.0 * 111320.0 * cosLat;
    const double ay = (points_[i].lat - points_[0].lat) / 1000000.0 * 110540.0;
    const double bx = (points_[i + 1].lon - points_[0].lon) / 1000000.0 * 111320.0 * cosLat;
    const double by = (points_[i + 1].lat - points_[0].lat) / 1000000.0 * 110540.0;
    const double px = (lon - points_[0].lon / 1000000.0) * 111320.0 * cosLat;
    const double py = (lat - points_[0].lat / 1000000.0) * 110540.0;
    const double sx = bx - ax;
    const double sy = by - ay;
    const double lengthSquared = sx * sx + sy * sy;
    double t = 0.0;
    if (lengthSquared > 0.0)
      t = std::max(0.0, std::min(1.0, ((px - ax) * sx + (py - ay) * sy) / lengthSquared));
    const double dx = px - (ax + t * sx);
    const double dy = py - (ay + t * sy);
    const double distance = std::sqrt(dx * dx + dy * dy);
    const double progress = cumulative_[i] + t * segmentLength_[i];
    double score = distance;
    if (progressInitialized_) {
      score += 0.08 * std::fabs(progress - expected);
      if (progress < progressMeters_ - 25.0)
        score += 0.5 * (progressMeters_ - 25.0 - progress);
    }
    if (score < bestScore) {
      bestScore = score;
      segment = i;
      crossTrack = distance;
      candidateProgress = progress;
    }
  }
}

inline Guidance Course::update(double lat, double lon, bool fixValid, double speedMps,
                               bool speedValid, uint32_t nowMs) {
  if (count_ < 2 || !fixValid || !std::isfinite(lat) || !std::isfinite(lon))
    return guidance_;

  size_t segment = 0;
  double crossTrack = 0.0;
  double candidateProgress = 0.0;
  findNearest(lat, lon, speedMps, speedValid, nowMs, segment, crossTrack, candidateProgress);
  if (!std::isfinite(crossTrack))
    return guidance_;

  if (!progressInitialized_ || candidateProgress >= progressMeters_ - 25.0 ||
      crossTrack <= 80.0)
    progressMeters_ = std::max(0.0, std::min(totalMeters_, candidateProgress));
  progressInitialized_ = true;
  lastUpdateMs_ = nowMs;

  if (crossTrack > 40.0) {
    if (!offCourseTimerActive_) {
      offCourseTimerActive_ = true;
      offCourseSinceMs_ = nowMs;
    }
  } else if (crossTrack < 25.0) {
    offCourseTimerActive_ = false;
  }

  if (totalMeters_ > 30.0 && progressMeters_ >= totalMeters_ - 15.0) {
    guidance_.state = Guidance::State::Arrived;
    offCourseTimerActive_ = false;
  } else if (offCourseTimerActive_ && nowMs - offCourseSinceMs_ >= 3000) {
    guidance_.state = Guidance::State::OffCourse;
  } else {
    guidance_.state = Guidance::State::OnCourse;
  }
  guidance_.crossTrackMeters = crossTrack;
  refreshGuidance(nowMs);
  return guidance_;
}

inline bool Course::encode(uint8_t *out, size_t capacity, size_t &length) const {
  if (!out || count_ < 2)
    return false;
  const size_t needed = 8 + (count_ - 1) * 4;
  if (needed > capacity)
    return false;
  auto put32 = [&](size_t offset, int32_t value) {
    const uint32_t v = static_cast<uint32_t>(value);
    out[offset + 0] = static_cast<uint8_t>(v & 0xFF);
    out[offset + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    out[offset + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    out[offset + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
  };
  auto put16 = [&](size_t offset, int16_t value) {
    const uint16_t v = static_cast<uint16_t>(value);
    out[offset + 0] = static_cast<uint8_t>(v & 0xFF);
    out[offset + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
  };
  put32(0, points_[0].lat);
  put32(4, points_[0].lon);
  for (size_t i = 1; i < count_; ++i) {
    const int64_t dLat = static_cast<int64_t>(points_[i].lat) - points_[i - 1].lat;
    const int64_t dLon = static_cast<int64_t>(points_[i].lon) - points_[i - 1].lon;
    if (dLat < -32767 || dLat > 32767 || dLon < -32767 || dLon > 32767)
      return false;
    put16(8 + (i - 1) * 4, static_cast<int16_t>(dLat));
    put16(8 + (i - 1) * 4 + 2, static_cast<int16_t>(dLon));
  }
  length = needed;
  return true;
}

} // namespace kycycle_course
