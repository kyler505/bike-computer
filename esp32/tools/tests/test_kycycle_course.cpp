// SPDX-License-Identifier: GPL-3.0-only
#include "../../lib/kycycle_ride/course.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>

using kycycle_course::Course;
using kycycle_course::Guidance;
using kycycle_course::Point;

static void loadText(Course &course, const std::string &text, const char *name = "test") {
  char path[] = "/tmp/kycycle-course-XXXXXX";
  const int fd = mkstemp(path);
  assert(fd >= 0);
  const ssize_t written = write(fd, text.data(), text.size());
  assert(written == static_cast<ssize_t>(text.size()));
  lseek(fd, 0, SEEK_SET);
  FILE *file = fdopen(fd, "r");
  assert(file);
  const bool loaded = course.loadGpx(file, name);
  std::fclose(file);
  unlink(path);
  assert(loaded);
}

static std::string trkPoint(double lat, double lon) {
  char line[128];
  std::snprintf(line, sizeof(line), "<trkpt lat=\"%.6f\" lon=\"%.6f\"></trkpt>",
                lat, lon);
  return line;
}

static std::string routeGpx(const std::vector<std::pair<double, double>> &points) {
  std::string gpx = "<gpx><trk><trkseg>";
  for (const auto &point : points)
    gpx += trkPoint(point.first, point.second);
  gpx += "</trkseg></trk></gpx>";
  return gpx;
}

static void testGpxParsingAndEncoding() {
  Course course;
  const std::string gpx =
      "<?xml version=\"1.0\"?><gpx xmlns=\"http://www.topografix.com/GPX/1/1\">"
      "<trk><trkseg>"
      "<trkpt lat=\"37.000000\" lon=\"-122.000000\"><ele>1</ele></trkpt>"
      "<trkpt lat=\"37.001000\" lon=\"-122.000000\"></trkpt>"
      "<trkpt lat=\"37.002000\" lon=\"-122.000000\"></trkpt>"
      "</trkseg><trkseg>"
      "<trkpt lat=\"37.003000\" lon=\"-122.000000\"></trkpt>"
      "<trkpt lat=\"37.004000\" lon=\"-122.000000\"></trkpt>"
      "</trkseg></trk></gpx>";
  loadText(course, gpx, "bridgeland");
  assert(course.active());
  assert(std::strcmp(course.name(), "bridgeland") == 0);
  assert(course.count() == 3); // the longest contiguous track segment wins
  assert(course.points()[0].lat == 37000000);

  uint8_t encoded[8 + (kycycle_course::kMaxRoutePoints - 1) * 4];
  size_t length = 0;
  assert(course.encode(encoded, sizeof(encoded), length));
  assert(length == 8 + (course.count() - 1) * 4);
  int32_t startLat = 0, startLon = 0;
  std::memcpy(&startLat, encoded, 4);
  std::memcpy(&startLon, encoded + 4, 4);
  assert(startLat == 37000000 && startLon == -122000000);
  int16_t dLat = 0, dLon = 0;
  std::memcpy(&dLat, encoded + 8, 2);
  std::memcpy(&dLon, encoded + 10, 2);
  assert(dLat == 1000 && dLon == 0);
}

static void testRtePointsAndNamespaces() {
  Course course;
  loadText(course,
           "<g:gpx xmlns:g=\"http://www.topografix.com/GPX/1/1\"><g:rte>"
           "<g:rtept lat=\"37.100000\" lon=\"-122.100000\"/>"
           "<g:rtept lat=\"37.101000\" lon=\"-122.100000\"/>"
           "</g:rte></g:gpx>");
  assert(course.active() && course.count() == 2);
  assert(course.points()[1].lat == 37101000);
}

static void testGuidanceTurnAndArrival() {
  Course course;
  loadText(course, routeGpx({{37.0, -122.0}, {37.0, -121.997}, {37.003, -121.997}}));
  auto guidance = course.guidance();
  assert(guidance.state == Guidance::State::OnCourse);
  assert(guidance.turnIcon == 2); // east then north is a left turn
  assert(guidance.turnDistanceMeters > 200 && guidance.turnDistanceMeters < 320);
  assert(guidance.remainingMeters > 500 && guidance.remainingMeters < 750);

  guidance = course.update(37.0, -122.0, true, 0.0, false, 1000);
  assert(guidance.state == Guidance::State::OnCourse && guidance.turnIcon == 2);
  guidance = course.update(37.0, -121.997, true, 6.0, true, 5000);
  assert(guidance.remainingMeters > 250 && guidance.remainingMeters < 400);
  guidance = course.update(37.003, -121.997, true, 6.0, true, 9000);
  assert(guidance.state == Guidance::State::Arrived);
  assert(guidance.remainingMeters <= 15);
  assert(guidance.turnIcon == 0);
}

static void testOffCourseAndRejoin() {
  Course course;
  loadText(course, routeGpx({{37.0, -122.0}, {37.002, -122.0}, {37.005, -122.0}}));
  auto guidance = course.update(37.0, -121.998, true, 0.0, false, 1000);
  assert(guidance.state == Guidance::State::OnCourse); // wait for hysteresis
  guidance = course.update(37.0, -121.998, true, 0.0, false, 4100);
  assert(guidance.state == Guidance::State::OffCourse);
  assert(guidance.crossTrackMeters > 150);
  guidance = course.update(37.001, -122.0, true, 3.0, true, 7000);
  assert(guidance.state == Guidance::State::OnCourse);
}

static void testLargeGpxIsBounded() {
  std::string gpx = "<gpx><trk><trkseg>";
  for (int i = 0; i < 1200; ++i) {
    const double lat = 37.0 + i * 0.00001;
    const double lon = -122.0 + std::sin(i / 30.0) * 0.0008;
    gpx += trkPoint(lat, lon);
  }
  gpx += "</trkseg></trk></gpx>";
  Course course;
  loadText(course, gpx);
  assert(course.active());
  assert(course.count() <= kycycle_course::kMaxRoutePoints);
  uint8_t encoded[8 + (kycycle_course::kMaxRoutePoints - 1) * 4];
  size_t length = 0;
  assert(course.encode(encoded, sizeof(encoded), length));
  assert(length == 8 + (course.count() - 1) * 4);
}

int main() {
  testGpxParsingAndEncoding();
  testRtePointsAndNamespaces();
  testGuidanceTurnAndArrival();
  testOffCourseAndRejoin();
  testLargeGpxIsBounded();
  std::puts("Kycycle course parser and guidance: all assertions passed");
  return 0;
}
