// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "standalone_ride.hpp"
#include "../time_format/iso8601_utc.hpp"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <limits>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace kycycle_ride {

struct TrackPoint {
  uint32_t capturedAtMs = 0;
  double latitude = 0.0;
  double longitude = 0.0;
  float speedMps = 0.0F;
  float altitudeMeters = 0.0F;
  bool altitudeAvailable = false;
};

struct TrackPreviewPoint {
  float x = 0.0F;
  float y = 0.0F;
  float altitudeMeters = 0.0F;
  bool altitudeAvailable = false;
};

struct TrackPreview {
  static constexpr size_t kCapacity = 96;
  uint32_t rawCount = 0;
  size_t count = 0;
  bool hasElevation = false;
  float minimumElevationMeters = 0.0F;
  float maximumElevationMeters = 0.0F;
  TrackPreviewPoint points[kCapacity]{};
};

// Completed rides are numbered *.ride files. While a ride is active, samples
// and summary snapshots are appended to active.track with fsync on each write.
// The active journal is replaced atomically by a completed ride on save or
// recovered into one at the next boot.
class History {
public:
  enum class Direction { Newest, Older, Newer };
  enum class Result { Found, Empty, Unavailable };

  struct Entry {
    uint32_t id = 0;
    uint32_t activeMs = 0;
    uint32_t distanceMeters = 0;
    uint32_t wallMs = 0;
    float maximumSpeedMps = 0.0F;
    uint32_t pointCount = 0;
  };

  explicit History(const char *directory) : directory_(directory) {}

  bool prepare() const {
    if (::mkdir(directory_, 0755) == 0)
      return true;
    if (errno != EEXIST)
      return false;
    struct stat info {};
    return ::stat(directory_, &info) == 0 && S_ISDIR(info.st_mode);
  }

  bool beginTrack(uint32_t startedAtMs, uint32_t epochSeconds) const {
    if (!prepare())
      return false;
    char path[160];
    activePath(path, sizeof(path));
    if (::access(path, F_OK) == 0)
      return false;
    const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
      return false;
    char text[64];
    const int length = std::snprintf(text, sizeof(text), "KYC3A %lu %lu\n",
                                     static_cast<unsigned long>(startedAtMs),
                                     static_cast<unsigned long>(epochSeconds));
    bool ok = length > 0 && writeAll(fd, text, length) && ::fsync(fd) == 0;
    if (::close(fd) != 0)
      ok = false;
    if (!ok)
      ::unlink(path);
    return ok;
  }

  bool appendTrackPoint(const TrackPoint &point, const Summary &summary) const {
    if (!validPoint(point))
      return false;
    char path[160];
    activePath(path, sizeof(path));
    char text[256];
    int length = point.altitudeAvailable
                     ? std::snprintf(text, sizeof(text),
                                     "P %lu %.7f %.7f %.3f %.2f\n",
                                     static_cast<unsigned long>(point.capturedAtMs),
                                     point.latitude, point.longitude,
                                     static_cast<double>(point.speedMps),
                                     static_cast<double>(point.altitudeMeters))
                     : std::snprintf(text, sizeof(text),
                                     "P %lu %.7f %.7f %.3f\n",
                                     static_cast<unsigned long>(point.capturedAtMs),
                                     point.latitude, point.longitude,
                                     static_cast<double>(point.speedMps));
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(text))
      return false;
    const int summaryLength = appendSummaryText(text + length, sizeof(text) - length, summary);
    if (summaryLength <= 0)
      return false;
    return appendText(path, text, length + summaryLength);
  }

  bool writeTrackSummary(const Summary &summary) const {
    char path[160];
    activePath(path, sizeof(path));
    char text[160];
    const int length = appendSummaryText(text, sizeof(text), summary);
    return length > 0 && appendText(path, text, length);
  }

  bool finishTrack(const Summary &summary, uint32_t &id) const {
    char active[160];
    activePath(active, sizeof(active));
    ActiveScan scan;
    if (!scanActive(active, scan) || (!scan.hasHeader && !scan.hasSummary && scan.points == 0))
      return false;
    Summary finalSummary = summary;
    if (finalSummary.phase == Phase::Idle)
      finalSummary = scan.latest;
    if (!scan.hasSummary && scan.points != 0) {
      finalSummary = scan.latest;
      finalSummary.phase = Phase::Paused;
      finalSummary.activeMs = scan.lastAtMs >= scan.firstAtMs
                                  ? scan.lastAtMs - scan.firstAtMs
                                  : 0;
      finalSummary.wallMs = finalSummary.activeMs;
      finalSummary.distanceMeters = 0.0;
      finalSummary.maximumSpeedMps = scan.maximumSpeedMps;
    }
    return finalize(active, finalSummary, scan.points, id, scan.epoch, scan.startedAtMs);
  }

  bool recover(uint32_t fallbackEpochSeconds, uint32_t &id) const {
    char active[160];
    activePath(active, sizeof(active));
    ActiveScan scan;
    if (!scanActive(active, scan)) {
      if (::access(active, F_OK) == 0)
        ::unlink(active);
      return false;
    }
    if (!scan.hasHeader && !scan.hasSummary && scan.points == 0) {
      ::unlink(active);
      return false;
    }
    Summary summary = scan.latest;
    if (!scan.hasSummary) {
      summary.phase = Phase::Finished;
      summary.activeMs = scan.lastAtMs >= scan.firstAtMs
                             ? scan.lastAtMs - scan.firstAtMs
                             : 0;
      summary.wallMs = summary.activeMs;
      summary.distanceMeters = 0.0;
      summary.maximumSpeedMps = scan.maximumSpeedMps;
    }
    if (scan.epoch == 0)
      scan.epoch = fallbackEpochSeconds;
    return finalize(active, summary, scan.points, id, scan.epoch, scan.startedAtMs);
  }

  Result read(Direction direction, uint32_t anchor, Entry &entry) const {
    uint32_t id = 0;
    const auto result = select(direction, anchor, id);
    if (result != Result::Found)
      return result;
    return readById(id, entry);
  }

  Result readById(uint32_t id, Entry &entry) const {
    char path[160];
    filePath(path, sizeof(path), id);
    FILE *file = std::fopen(path, "r");
    if (!file)
      return Result::Unavailable;
    char line[256];
    const bool read = std::fgets(line, sizeof(line), file) != nullptr;
    std::fclose(file);
    if (!read)
      return Result::Unavailable;
    unsigned long activeMs = 0, wallMs = 0, meters = 0, pointCount = 0;
    double distanceMeters = 0.0;
    float maximumSpeed = 0.0F;
    if (std::sscanf(line, "KYC3 %lu %lu %lf %f %*u %lu",
                    &activeMs, &wallMs, &distanceMeters, &maximumSpeed,
                    &pointCount) == 5) {
      if (activeMs > UINT32_MAX || wallMs > UINT32_MAX ||
          distanceMeters < 0.0 || !std::isfinite(distanceMeters) ||
          !std::isfinite(maximumSpeed) || maximumSpeed < 0.0F ||
          pointCount > UINT32_MAX)
        return Result::Unavailable;
      entry = {id, static_cast<uint32_t>(activeMs), static_cast<uint32_t>(std::lround(distanceMeters)),
               static_cast<uint32_t>(wallMs), maximumSpeed, static_cast<uint32_t>(pointCount)};
      return Result::Found;
    }
    if (std::sscanf(line, "KYC1 %lu %lu", &activeMs, &meters) == 2) {
      if (activeMs > UINT32_MAX || meters > UINT32_MAX)
        return Result::Unavailable;
      entry = {id, static_cast<uint32_t>(activeMs), static_cast<uint32_t>(meters),
               static_cast<uint32_t>(activeMs), 0.0F, 0};
      return Result::Found;
    }
    return Result::Unavailable;
  }

  Result preview(uint32_t id, TrackPreview &preview) const {
    preview = {};
    char path[160];
    filePath(path, sizeof(path), id);
    FILE *file = std::fopen(path, "r");
    if (!file)
      return Result::Unavailable;
    char line[256];
    if (!std::fgets(line, sizeof(line), file)) {
      std::fclose(file);
      return Result::Unavailable;
    }
    size_t rawCount = 0;
    double minLat = 0.0, maxLat = 0.0, minLon = 0.0, maxLon = 0.0;
    float minElevation = 0.0F, maxElevation = 0.0F;
    bool hasElevation = false;
    bool first = true;
    while (std::fgets(line, sizeof(line), file)) {
      TrackPoint point;
      if (!parsePointLine(line, point))
        continue;
      if (first) {
        minLat = maxLat = point.latitude;
        minLon = maxLon = point.longitude;
        first = false;
      } else {
        if (point.latitude < minLat) minLat = point.latitude;
        if (point.latitude > maxLat) maxLat = point.latitude;
        if (point.longitude < minLon) minLon = point.longitude;
        if (point.longitude > maxLon) maxLon = point.longitude;
      }
      if (point.altitudeAvailable) {
        if (!hasElevation) {
          minElevation = maxElevation = point.altitudeMeters;
          hasElevation = true;
        } else {
          minElevation = std::min(minElevation, point.altitudeMeters);
          maxElevation = std::max(maxElevation, point.altitudeMeters);
        }
      }
      ++rawCount;
    }
    if (rawCount == 0) {
      std::fclose(file);
      return Result::Empty;
    }
    const size_t wanted = rawCount < TrackPreview::kCapacity ? rawCount : TrackPreview::kCapacity;
    double latitudes[TrackPreview::kCapacity]{};
    double longitudes[TrackPreview::kCapacity]{};
    float elevations[TrackPreview::kCapacity]{};
    bool elevationAvailable[TrackPreview::kCapacity]{};
    std::rewind(file);
    std::fgets(line, sizeof(line), file);
    size_t index = 0, next = 0;
    while (std::fgets(line, sizeof(line), file)) {
      TrackPoint point;
      if (!parsePointLine(line, point))
        continue;
      while (next < wanted) {
        const size_t target = wanted == 1 ? 0 : next * (rawCount - 1) / (wanted - 1);
        if (index < target)
          break;
        latitudes[next] = point.latitude;
        longitudes[next] = point.longitude;
        elevations[next] = point.altitudeMeters;
        elevationAvailable[next] = point.altitudeAvailable;
        ++next;
      }
      ++index;
    }
    std::fclose(file);
    preview.rawCount = static_cast<uint32_t>(rawCount);
    preview.count = std::min(next, wanted);
    preview.hasElevation = hasElevation;
    preview.minimumElevationMeters = minElevation;
    preview.maximumElevationMeters = maxElevation;
    const double latSpan = maxLat - minLat;
    const double lonSpan = maxLon - minLon;
    for (size_t i = 0; i < preview.count; ++i) {
      preview.points[i].x = lonSpan > 1e-12 ? static_cast<float>((longitudes[i] - minLon) / lonSpan) : 0.5F;
      preview.points[i].y = latSpan > 1e-12 ? static_cast<float>((latitudes[i] - minLat) / latSpan) : 0.5F;
      preview.points[i].altitudeMeters = elevations[i];
      preview.points[i].altitudeAvailable = elevationAvailable[i];
    }
    return Result::Found;
  }

  // Compatibility helper for summary-only records. Active tracks use the
  // methods above so their points are preserved.
  bool exportTcx(uint32_t id) const;
  bool exportFit(uint32_t id) const;

  bool exportRide(uint32_t id) const {
    const bool tcx = exportTcx(id);
    const bool fit = exportFit(id);
    return tcx && fit;
  }

  bool save(const Summary &summary) const {
    if (!prepare())
      return false;
    uint32_t newest = 0;
    if (select(Direction::Newest, 0, newest) == Result::Unavailable || newest == UINT32_MAX)
      return false;
    char path[160], temporary[160], text[96];
    filePath(path, sizeof(path), newest + 1);
    std::snprintf(temporary, sizeof(temporary), "%s/pending", directory_);
    const auto distance = static_cast<unsigned long>(std::lround(summary.distanceMeters));
    const int length = std::snprintf(text, sizeof(text), "KYC1 %lu %lu\n",
                                     static_cast<unsigned long>(summary.activeMs), distance);
    const int fd = ::open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
      return false;
    const bool written = writeAll(fd, text, length) && ::fsync(fd) == 0;
    const bool closed = ::close(fd) == 0;
    if (written && closed && ::rename(temporary, path) == 0)
      return true;
    ::unlink(temporary);
    return false;
  }

private:
  struct ActiveScan {
    bool hasHeader = false;
    uint32_t epoch = 0;
    uint32_t startedAtMs = 0;
    Summary latest{};
    size_t points = 0;
    uint32_t firstAtMs = 0;
    uint32_t lastAtMs = 0;
    float maximumSpeedMps = 0.0F;
    bool hasSummary = false;
  };

  struct RideMeta {
    uint32_t activeMs = 0;
    uint32_t wallMs = 0;
    double distanceMeters = 0.0;
    float maximumSpeedMps = 0.0F;
    uint32_t epoch = 0;
    uint32_t startedAtMs = 0;
    bool hasStartedAtMs = false;
  };

  struct RideScan {
    RideMeta meta{};
    size_t points = 0;
    uint32_t firstAtMs = 0;
  };

  struct ExportWriter {
    int fd = -1;
    bool ok = true;

    bool writeRaw(const void *data, size_t length) {
      if (!ok || !writeAll(fd, static_cast<const char *>(data), length))
        ok = false;
      return ok;
    }

    bool writeCrc(uint16_t &crc, const void *data, size_t length) {
      if (!writeRaw(data, length))
        return false;
      const auto *bytes = static_cast<const uint8_t *>(data);
      for (size_t i = 0; i < length; ++i) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit)
          crc = static_cast<uint16_t>((crc & 1) ? ((crc >> 1) ^ 0xA001) : (crc >> 1));
      }
      return true;
    }
  };

  int ridePath(char *path, size_t size, uint32_t id, const char *extension) const {
    return std::snprintf(path, size, "%s/%lu.%s", directory_, static_cast<unsigned long>(id), extension);
  }

  static bool parseRideMeta(const char *line, RideMeta &meta) {
    unsigned long activeMs = 0, wallMs = 0, epoch = 0, pointCount = 0, startedAtMs = 0;
    double distance = 0.0;
    float maximumSpeed = 0.0F;
    const int parsed = std::sscanf(line, "KYC3 %lu %lu %lf %f %lu %lu %lu",
                                   &activeMs, &wallMs, &distance, &maximumSpeed,
                                   &epoch, &pointCount, &startedAtMs);
    if ((parsed != 6 && parsed != 7) || activeMs > UINT32_MAX || wallMs > UINT32_MAX ||
        epoch > UINT32_MAX || startedAtMs > UINT32_MAX ||
        !std::isfinite(distance) || distance < 0.0 ||
        !std::isfinite(maximumSpeed) || maximumSpeed < 0.0F)
      return false;
    meta = {static_cast<uint32_t>(activeMs), static_cast<uint32_t>(wallMs), distance, maximumSpeed,
            static_cast<uint32_t>(epoch), static_cast<uint32_t>(startedAtMs), parsed == 7};
    return true;
  }

  bool scanRide(uint32_t id, RideScan &scan) const {
    scan = {};
    char path[160];
    ridePath(path, sizeof(path), id, "ride");
    FILE *file = std::fopen(path, "r");
    if (!file)
      return false;
    char line[256];
    if (!std::fgets(line, sizeof(line), file) || !parseRideMeta(line, scan.meta)) {
      std::fclose(file);
      return false;
    }
    while (std::fgets(line, sizeof(line), file)) {
      TrackPoint point;
      if (!parsePointLine(line, point))
        continue;
      if (scan.points == 0)
        scan.firstAtMs = point.capturedAtMs;
      ++scan.points;
    }
    std::fclose(file);
    return scan.points > 0;
  }

  static bool formatExportUtc(uint64_t epochSeconds, char *out, size_t capacity) {
    const time_t value = static_cast<time_t>(epochSeconds);
    tm utc{};
    if (!gmtime_r(&value, &utc))
      return false;
    return time_format::formatUtcIso8601(out, capacity, utc);
  }

  static double haversineMeters(const TrackPoint &a, const TrackPoint &b) {
    constexpr double kPi = 3.14159265358979323846;
    const double lat1 = a.latitude * kPi / 180.0;
    const double lat2 = b.latitude * kPi / 180.0;
    const double dLat = (b.latitude - a.latitude) * kPi / 180.0;
    const double dLon = (b.longitude - a.longitude) * kPi / 180.0;
    const double h = std::sin(dLat / 2.0) * std::sin(dLat / 2.0) +
                     std::cos(lat1) * std::cos(lat2) *
                         std::sin(dLon / 2.0) * std::sin(dLon / 2.0);
    return 2.0 * 6371000.0 * std::atan2(std::sqrt(h), std::sqrt(std::max(0.0, 1.0 - h)));
  }

  static void putLe16(uint8_t *out, uint16_t value) {
    out[0] = static_cast<uint8_t>(value & 0xFF);
    out[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
  }

  static void putLe32(uint8_t *out, uint32_t value) {
    out[0] = static_cast<uint8_t>(value & 0xFF);
    out[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    out[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    out[3] = static_cast<uint8_t>((value >> 24) & 0xFF);
  }

  static uint32_t fitDate(uint64_t epochSeconds) {
    constexpr uint64_t kFitEpochOffset = 631065600ULL;
    return epochSeconds >= kFitEpochOffset ? static_cast<uint32_t>(epochSeconds - kFitEpochOffset) : 0;
  }

  static uint16_t fitAltitude(float meters) {
    if (!std::isfinite(meters) || meters < -500.0F || meters > 13000.0F)
      return UINT16_MAX;
    const long value = std::lround((static_cast<double>(meters) + 500.0) * 5.0);
    return static_cast<uint16_t>(std::min<long>(UINT16_MAX - 1,
                                                std::max<long>(0, value)));
  }

  static uint16_t fitSpeed(float metersPerSecond) {
    if (!std::isfinite(metersPerSecond) || metersPerSecond <= 0.0F)
      return 0;
    const long value = std::lround(static_cast<double>(metersPerSecond) * 1000.0);
    return static_cast<uint16_t>(std::min<long>(65535, std::max<long>(0, value)));
  }

  static uint32_t fitDistance(double meters) {
    if (!std::isfinite(meters) || meters <= 0.0)
      return 0;
    return static_cast<uint32_t>(std::min<double>(4294967295.0, std::max<double>(0.0, meters * 100.0)));
  }

  static int32_t fitSemicircles(double degrees) {
    const double value = degrees * 2147483648.0 / 180.0;
    if (value >= 2147483647.0)
      return 2147483647;
    if (value <= -2147483648.0)
      return -2147483647 - 1;
    return static_cast<int32_t>(std::lround(value));
  }

  static bool commitExportFile(int fd, const char *temporary, const char *path) {
    bool ok = ::fsync(fd) == 0;
    if (::close(fd) != 0)
      ok = false;
    if (ok && ::rename(temporary, path) == 0)
      return true;
    if (ok) {
      ::unlink(path);
      if (::rename(temporary, path) == 0)
        return true;
    }
    ::unlink(temporary);
    return false;
  }

  static bool writeDefinition(ExportWriter &writer, uint16_t &crc, uint8_t local,
                              uint16_t global, const uint8_t *fields, uint8_t count) {
    uint8_t header[8] = {static_cast<uint8_t>(0x40 | local), 0, 0,
                         static_cast<uint8_t>(global & 0xFF),
                         static_cast<uint8_t>((global >> 8) & 0xFF), count, 0, 0};
    if (!writer.writeCrc(crc, header, 6))
      return false;
    return writer.writeCrc(crc, fields, static_cast<size_t>(count) * 3);
  }

  static bool writeDataMessage(ExportWriter &writer, uint16_t &crc, uint8_t local,
                               const void *payload, size_t length) {
    const uint8_t header = local;
    if (!writer.writeCrc(crc, &header, 1))
      return false;
    return writer.writeCrc(crc, payload, length);
  }

  bool writeFitRide(uint32_t id, const RideScan &scan, int fd) const {
    ExportWriter writer{fd};
    uint16_t crc = 0;
    uint8_t header[14]{};
    header[0] = 14;
    header[1] = 0x10;
    header[2] = 0x81;
    header[3] = 0x08;
    const uint64_t dataSize = 290ULL + 21ULL * scan.points;
    if (dataSize > UINT32_MAX)
      return false;
    putLe32(header + 4, static_cast<uint32_t>(dataSize));
    std::memcpy(header + 8, ".FIT", 4);
    uint16_t headerCrc = 0;
    for (size_t i = 0; i < 12; ++i) {
      headerCrc ^= header[i];
      for (int bit = 0; bit < 8; ++bit)
        headerCrc = static_cast<uint16_t>((headerCrc & 1) ? ((headerCrc >> 1) ^ 0xA001) : (headerCrc >> 1));
    }
    putLe16(header + 12, headerCrc);
    if (!writer.writeCrc(crc, header, 12) || !writer.writeCrc(crc, header + 12, 2))
      return false;

    static const uint8_t fileFields[] = {0, 1, 0x00, 1, 2, 0x84, 2, 2, 0x84,
                                         3, 4, 0x8C, 4, 4, 0x86};
    static const uint8_t eventFields[] = {253, 4, 0x86, 0, 1, 0x00, 1, 1, 0x00, 4, 1, 0x02};
    static const uint8_t recordFields[] = {
        253, 4, 0x86, 0, 4, 0x85, 1, 4, 0x85, 2, 2, 0x84, 5, 4, 0x86,
        6, 2, 0x84};
    static const uint8_t lapFields[] = {254, 2, 0x84, 253, 4, 0x86, 0, 1, 0x00,
                                        1, 1, 0x00, 2, 4, 0x86, 7, 4, 0x86,
                                        8, 4, 0x86, 9, 4, 0x86, 13, 2, 0x84,
                                        14, 2, 0x84, 25, 1, 0x00};
    static const uint8_t sessionFields[] = {254, 2, 0x84, 253, 4, 0x86, 0, 1, 0x00,
                                            1, 1, 0x00, 2, 4, 0x86, 5, 1, 0x00,
                                            6, 1, 0x00, 7, 4, 0x86, 8, 4, 0x86,
                                            9, 4, 0x86, 14, 2, 0x84, 15, 2, 0x84,
                                            25, 2, 0x84, 26, 2, 0x84};
    static const uint8_t activityFields[] = {253, 4, 0x86, 0, 4, 0x86, 1, 2, 0x84,
                                             2, 1, 0x00, 3, 1, 0x00, 4, 1, 0x00,
                                             5, 4, 0x86};

    const uint64_t startEpoch = scan.meta.epoch;
    const uint64_t endEpoch = startEpoch + static_cast<uint64_t>(scan.meta.wallMs) / 1000ULL;
    const uint32_t startFit = fitDate(startEpoch);
    const uint32_t endFit = fitDate(endEpoch);
    const uint32_t activeMs = scan.meta.activeMs;
    const uint32_t distanceCm = fitDistance(scan.meta.distanceMeters);
    const uint16_t maxSpeed = fitSpeed(scan.meta.maximumSpeedMps);
    const double activeSeconds = activeMs / 1000.0;
    const double averageSpeed = activeSeconds > 0.0 ? scan.meta.distanceMeters / activeSeconds : 0.0;
    const uint16_t avgSpeed = fitSpeed(static_cast<float>(averageSpeed));

    if (!writeDefinition(writer, crc, 0, 0, fileFields, 5) ||
        !writeDefinition(writer, crc, 4, 21, eventFields, 4) ||
        !writeDefinition(writer, crc, 1, 20, recordFields, 6) ||
        !writeDefinition(writer, crc, 2, 19, lapFields, 11) ||
        !writeDefinition(writer, crc, 3, 18, sessionFields, 14) ||
        !writeDefinition(writer, crc, 5, 34, activityFields, 7))
      return false;

    uint8_t fileId[13]{};
    fileId[0] = 4;
    putLe16(fileId + 1, 255);
    putLe16(fileId + 3, 0);
    putLe32(fileId + 5, 0);
    putLe32(fileId + 9, startFit);
    if (!writeDataMessage(writer, crc, 0, fileId, sizeof(fileId)))
      return false;

    uint8_t event[7]{};
    putLe32(event, startFit);
    event[4] = 0;
    event[5] = 0;
    event[6] = 0;
    if (!writeDataMessage(writer, crc, 4, event, sizeof(event)))
      return false;

    char rideFile[160];
    ridePath(rideFile, sizeof(rideFile), id, "ride");
    FILE *src = std::fopen(rideFile, "r");
    if (!src)
      return false;
    char line[256];
    std::fgets(line, sizeof(line), src);
    TrackPoint previous{};
    bool hasPrevious = false;
    double cumulativeMeters = 0.0;
    uint32_t baseMs = scan.meta.hasStartedAtMs ? scan.meta.startedAtMs : scan.firstAtMs;
    bool ok = true;
    while (ok && std::fgets(line, sizeof(line), src)) {
      TrackPoint point;
      if (!parsePointLine(line, point))
        continue;
      if (hasPrevious)
        cumulativeMeters += haversineMeters(previous, point);
      previous = point;
      hasPrevious = true;
      const uint32_t elapsedMs = static_cast<uint32_t>(point.capturedAtMs - baseMs);
      const uint32_t timestamp = fitDate(startEpoch + static_cast<uint64_t>(elapsedMs) / 1000ULL);
      uint8_t record[20]{};
      putLe32(record, timestamp);
      putLe32(record + 4, static_cast<uint32_t>(fitSemicircles(point.latitude)));
      putLe32(record + 8, static_cast<uint32_t>(fitSemicircles(point.longitude)));
      const float altitude =
          point.altitudeAvailable
              ? point.altitudeMeters
              : std::numeric_limits<float>::quiet_NaN();
      putLe16(record + 12, fitAltitude(altitude));
      putLe32(record + 14, fitDistance(cumulativeMeters));
      putLe16(record + 18, fitSpeed(point.speedMps));
      ok = writeDataMessage(writer, crc, 1, record, sizeof(record));
    }
    std::fclose(src);
    if (!ok)
      return false;

    putLe32(event, endFit);
    event[5] = 1;
    if (!writeDataMessage(writer, crc, 4, event, sizeof(event)))
      return false;

    uint8_t lap[29]{};
    putLe16(lap, 0);
    putLe32(lap + 2, endFit);
    lap[6] = 9;
    lap[7] = 1;
    putLe32(lap + 8, startFit);
    putLe32(lap + 12, scan.meta.wallMs);
    putLe32(lap + 16, activeMs);
    putLe32(lap + 20, distanceCm);
    putLe16(lap + 24, avgSpeed);
    putLe16(lap + 26, maxSpeed);
    lap[28] = 2;
    if (!writeDataMessage(writer, crc, 2, lap, sizeof(lap)))
      return false;

    uint8_t session[34]{};
    putLe16(session, 0);
    putLe32(session + 2, endFit);
    session[6] = 8;
    session[7] = 1;
    putLe32(session + 8, startFit);
    session[12] = 2;
    session[13] = 0;
    putLe32(session + 14, scan.meta.wallMs);
    putLe32(session + 18, activeMs);
    putLe32(session + 22, distanceCm);
    putLe16(session + 26, avgSpeed);
    putLe16(session + 28, maxSpeed);
    putLe16(session + 30, 0);
    putLe16(session + 32, 1);
    if (!writeDataMessage(writer, crc, 3, session, sizeof(session)))
      return false;

    uint8_t activity[17]{};
    putLe32(activity, endFit);
    putLe32(activity + 4, activeMs);
    putLe16(activity + 8, 1);
    activity[10] = 0;
    activity[11] = 26;
    activity[12] = 1;
    putLe32(activity + 13, endFit);
    if (!writeDataMessage(writer, crc, 5, activity, sizeof(activity)))
      return false;

    uint8_t crcBytes[2]{};
    putLe16(crcBytes, crc);
    if (!writer.writeRaw(crcBytes, sizeof(crcBytes)))
      return false;
    return writer.ok;
  }

  static bool writeAll(int fd, const char *data, size_t length) {
    size_t offset = 0;
    while (offset < length) {
      const ssize_t written = ::write(fd, data + offset, length - offset);
      if (written <= 0)
        return false;
      offset += static_cast<size_t>(written);
    }
    return true;
  }

  static bool appendText(const char *path, const char *data, size_t length) {
    const int fd = ::open(path, O_WRONLY | O_APPEND);
    if (fd < 0)
      return false;
    bool ok = writeAll(fd, data, length) && ::fsync(fd) == 0;
    if (::close(fd) != 0)
      ok = false;
    return ok;
  }

  static int appendSummaryText(char *out, size_t capacity, const Summary &summary) {
    return std::snprintf(out, capacity, "S %u %lu %lu %.2f %.3f\n",
                         static_cast<unsigned>(summary.phase),
                         static_cast<unsigned long>(summary.activeMs),
                         static_cast<unsigned long>(summary.wallMs),
                         summary.distanceMeters,
                         static_cast<double>(summary.maximumSpeedMps));
  }

  static bool validPoint(const TrackPoint &point) {
    return std::isfinite(point.latitude) && std::isfinite(point.longitude) &&
           point.latitude >= -90.0 && point.latitude <= 90.0 &&
           point.longitude >= -180.0 && point.longitude <= 180.0 &&
           std::isfinite(point.speedMps) && point.speedMps >= 0.0F &&
           point.speedMps < 1000.0F &&
           (!point.altitudeAvailable ||
            (std::isfinite(point.altitudeMeters) &&
             point.altitudeMeters >= -500.0F &&
             point.altitudeMeters <= 13000.0F));
  }

  static bool parsePointLine(const char *line, TrackPoint &point) {
    unsigned long capturedAtMs = 0;
    double latitude = 0.0, longitude = 0.0;
    float speedMps = 0.0F;
    float altitudeMeters = 0.0F;
    const int fields = std::sscanf(line, "P %lu %lf %lf %f %f",
                                   &capturedAtMs, &latitude, &longitude,
                                   &speedMps, &altitudeMeters);
    if (fields < 4 || capturedAtMs > UINT32_MAX)
      return false;
    point = {static_cast<uint32_t>(capturedAtMs), latitude, longitude, speedMps,
             altitudeMeters, fields == 5};
    return validPoint(point);
  }

  bool scanActive(const char *path, ActiveScan &scan) const {
    scan = {};
    FILE *file = std::fopen(path, "r");
    if (!file)
      return false;
    char line[256];
    bool hasHeader = false;
    while (std::fgets(line, sizeof(line), file)) {
      if (std::strncmp(line, "KYC3A ", 6) == 0) {
        unsigned long started = 0, epoch = 0;
        if (std::sscanf(line, "KYC3A %lu %lu", &started, &epoch) == 2 &&
            started <= UINT32_MAX && epoch <= UINT32_MAX) {
          scan.epoch = static_cast<uint32_t>(epoch);
          scan.startedAtMs = static_cast<uint32_t>(started);
          hasHeader = true;
        }
      } else if (line[0] == 'P' && line[1] == ' ') {
        TrackPoint point;
        if (!parsePointLine(line, point))
          continue;
        if (scan.points == 0 || static_cast<int32_t>(point.capturedAtMs - scan.lastAtMs) > 0) {
          if (scan.points == 0)
            scan.firstAtMs = point.capturedAtMs;
          scan.lastAtMs = point.capturedAtMs;
        }
        ++scan.points;
        if (point.speedMps > scan.maximumSpeedMps)
          scan.maximumSpeedMps = point.speedMps;
      } else if (line[0] == 'S' && line[1] == ' ') {
        unsigned phase = 0;
        unsigned long activeMs = 0, wallMs = 0;
        double distance = 0.0;
        float maxSpeed = 0.0F;
        if (std::sscanf(line, "S %u %lu %lu %lf %f",
                        &phase, &activeMs, &wallMs, &distance, &maxSpeed) == 5 &&
            phase <= static_cast<unsigned>(Phase::Finished) &&
            activeMs <= UINT32_MAX && wallMs <= UINT32_MAX &&
            std::isfinite(distance) && distance >= 0.0 &&
            std::isfinite(maxSpeed) && maxSpeed >= 0.0F) {
          scan.latest = {static_cast<Phase>(phase), static_cast<uint32_t>(activeMs),
                         static_cast<uint32_t>(wallMs), distance, maxSpeed};
          scan.hasSummary = true;
        }
      }
    }
    std::fclose(file);
    scan.hasHeader = hasHeader;
    return hasHeader || scan.points != 0 || scan.hasSummary;
  }

  bool finalize(const char *active, const Summary &summary, size_t expectedPoints,
                uint32_t &id, uint32_t epoch = 0, uint32_t startedAtMs = 0) const {
    if (!prepare())
      return false;
    uint32_t newest = 0;
    const auto selected = select(Direction::Newest, 0, newest);
    if (selected == Result::Unavailable || newest == UINT32_MAX)
      return false;
    char path[160], temporary[160];
    filePath(path, sizeof(path), newest + 1);
    std::snprintf(temporary, sizeof(temporary), "%s/pending", directory_);
    const int fd = ::open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
      return false;
    char header[192];
    const int headerLength = std::snprintf(
        header, sizeof(header), "KYC3 %lu %lu %.2f %.3f %lu %lu %lu\n",
        static_cast<unsigned long>(summary.activeMs),
        static_cast<unsigned long>(summary.wallMs), summary.distanceMeters,
        static_cast<double>(summary.maximumSpeedMps),
        static_cast<unsigned long>(epoch),
        static_cast<unsigned long>(expectedPoints),
        static_cast<unsigned long>(startedAtMs));
    bool ok = headerLength > 0 && writeAll(fd, header, static_cast<size_t>(headerLength));
    FILE *src = std::fopen(active, "r");
    if (!src) {
      ok = false;
    } else {
      char line[256];
      while (ok && std::fgets(line, sizeof(line), src)) {
        TrackPoint point;
        if (!parsePointLine(line, point))
          continue;
        char text[160];
        const int length =
            point.altitudeAvailable
                ? std::snprintf(text, sizeof(text), "P %lu %.7f %.7f %.3f %.2f\n",
                                static_cast<unsigned long>(point.capturedAtMs),
                                point.latitude, point.longitude,
                                static_cast<double>(point.speedMps),
                                static_cast<double>(point.altitudeMeters))
                : std::snprintf(text, sizeof(text), "P %lu %.7f %.7f %.3f\n",
                                static_cast<unsigned long>(point.capturedAtMs),
                                point.latitude, point.longitude,
                                static_cast<double>(point.speedMps));
        ok = length > 0 && writeAll(fd, text, static_cast<size_t>(length));
      }
      std::fclose(src);
    }
    if (ok && ::fsync(fd) != 0)
      ok = false;
    if (::close(fd) != 0)
      ok = false;
    if (ok && ::rename(temporary, path) == 0) {
      ::unlink(active);
      id = newest + 1;
      return true;
    }
    ::unlink(temporary);
    return false;
  }

  void activePath(char *path, size_t size) const {
    std::snprintf(path, size, "%s/active.track", directory_);
  }

  void filePath(char *path, size_t size, uint32_t id) const {
    std::snprintf(path, size, "%s/%lu.ride", directory_, static_cast<unsigned long>(id));
  }

  Result select(Direction direction, uint32_t anchor, uint32_t &best) const {
    DIR *dir = ::opendir(directory_);
    if (!dir)
      return errno == ENOENT ? Result::Empty : Result::Unavailable;
    for (;;) {
      errno = 0;
      auto *file = ::readdir(dir);
      if (!file)
        break;
      const char *name = file->d_name;
      if (*name < '1' || *name > '9')
        continue;
      char *suffix;
      const auto id = std::strtoull(name, &suffix, 10);
      if (id > UINT32_MAX || std::strcmp(suffix, ".ride") != 0)
        continue;
      if ((direction == Direction::Newest && id > best) ||
          (direction == Direction::Older && id < anchor && id > best) ||
          (direction == Direction::Newer && id > anchor && (best == 0 || id < best))) {
        best = static_cast<uint32_t>(id);
      }
    }
    const bool failed = errno != 0;
    ::closedir(dir);
    if (failed)
      return Result::Unavailable;
    return best ? Result::Found : Result::Empty;
  }

  const char *directory_;
};

inline bool History::exportTcx(uint32_t id) const {
  RideScan scan{};
  if (!scanRide(id, scan))
    return false;
  char path[160], temporary[192];
  ridePath(path, sizeof(path), id, "tcx");
  std::snprintf(temporary, sizeof(temporary), "%s.tmp", path);
  const int fd = ::open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0)
    return false;
  bool ok = true;
  auto writeText = [&](const char *text) {
    ok = ok && writeAll(fd, text, std::strlen(text));
  };
  char startIso[32]{};
  if (!formatExportUtc(scan.meta.epoch, startIso, sizeof(startIso))) {
    ::close(fd);
    ::unlink(temporary);
    return false;
  }
  char block[640];
  int length = std::snprintf(
      block, sizeof(block),
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<TrainingCenterDatabase xmlns=\"http://www.garmin.com/xmlschemas/TrainingCenterDatabase/v2\">\n"
      "  <Activities>\n"
      "    <Activity Sport=\"Biking\">\n"
      "      <Id>%s</Id>\n"
      "      <Lap StartTime=\"%s\">\n"
      "        <TotalTimeSeconds>%.3f</TotalTimeSeconds>\n"
      "        <DistanceMeters>%.2f</DistanceMeters>\n"
      "        <MaximumSpeed>%.3f</MaximumSpeed>\n"
      "        <Calories>0</Calories>\n"
      "        <Intensity>Active</Intensity>\n"
      "        <TriggerMethod>Manual</TriggerMethod>\n"
      "        <Track>\n",
      startIso, startIso, scan.meta.activeMs / 1000.0, scan.meta.distanceMeters,
      static_cast<double>(scan.meta.maximumSpeedMps));
  if (length <= 0 || static_cast<size_t>(length) >= sizeof(block))
    ok = false;
  else
    writeText(block);

  char rideFile[160];
  ridePath(rideFile, sizeof(rideFile), id, "ride");
  FILE *src = std::fopen(rideFile, "r");
  if (!src) {
    ::close(fd);
    ::unlink(temporary);
    return false;
  }
  char line[256];
  std::fgets(line, sizeof(line), src);
  TrackPoint previous{};
  bool hasPrevious = false;
  double cumulativeMeters = 0.0;
  const uint32_t baseMs = scan.meta.hasStartedAtMs ? scan.meta.startedAtMs : scan.firstAtMs;
  while (ok && std::fgets(line, sizeof(line), src)) {
    TrackPoint point;
    if (!parsePointLine(line, point))
      continue;
    if (hasPrevious)
      cumulativeMeters += haversineMeters(previous, point);
    previous = point;
    hasPrevious = true;
    const uint32_t elapsedMs = static_cast<uint32_t>(point.capturedAtMs - baseMs);
    const uint64_t timestamp = static_cast<uint64_t>(scan.meta.epoch) + elapsedMs / 1000ULL;
    char timeIso[32]{};
    if (!formatExportUtc(timestamp, timeIso, sizeof(timeIso))) {
      ok = false;
      break;
    }
    char altitudeBlock[80]{};
    if (point.altitudeAvailable)
      std::snprintf(altitudeBlock, sizeof(altitudeBlock),
                    "          <AltitudeMeters>%.2f</AltitudeMeters>\\n",
                    static_cast<double>(point.altitudeMeters));
    length = std::snprintf(
        block, sizeof(block),
        "        <Trackpoint>\n"
        "          <Time>%s</Time>\n"
        "          <Position>\n"
        "            <LatitudeDegrees>%.7f</LatitudeDegrees>\n"
        "            <LongitudeDegrees>%.7f</LongitudeDegrees>\n"
        "          </Position>\n"
        "%s"
        "          <DistanceMeters>%.2f</DistanceMeters>\n"
        "        </Trackpoint>\n",
        timeIso, point.latitude, point.longitude, altitudeBlock,
        cumulativeMeters);
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(block)) {
      ok = false;
      break;
    }
    ok = writeAll(fd, block, static_cast<size_t>(length));
  }
  std::fclose(src);
  if (ok)
    writeText("        </Track>\n      </Lap>\n    </Activity>\n  </Activities>\n"
              "</TrainingCenterDatabase>\n");
  if (!ok) {
    ::close(fd);
    ::unlink(temporary);
    return false;
  }
  return commitExportFile(fd, temporary, path);
}

inline bool History::exportFit(uint32_t id) const {
  RideScan scan{};
  if (!scanRide(id, scan))
    return false;
  char path[160], temporary[192];
  ridePath(path, sizeof(path), id, "fit");
  std::snprintf(temporary, sizeof(temporary), "%s.tmp", path);
  const int fd = ::open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0)
    return false;
  if (!writeFitRide(id, scan, fd)) {
    ::close(fd);
    ::unlink(temporary);
    return false;
  }
  return commitExportFile(fd, temporary, path);
}

} // namespace kycycle_ride
