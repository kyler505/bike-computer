// SPDX-License-Identifier: GPL-3.0-only
#include "../../lib/kycycle_ride/ride_history.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <string>

using kycycle_ride::Phase;
using kycycle_ride::Recorder;

static gnss_motion::Sample sample(uint32_t t, float mps, bool valid = true) {
  return {t, valid, valid, mps * 3.6F, 30.0, -95.0};
}
static void feed(Recorder &r, uint32_t t, float mps, bool valid = true) {
  r.observe(sample(t, mps, valid), t);
}
static bool near(double a, double b) { return std::abs(a-b) < 0.01; }

static void testTrackHistory() {
  using kycycle_ride::History;
  using kycycle_ride::Phase;
  char root[] = "/tmp/kycycle-track-XXXXXX";
  assert(::mkdtemp(root));
  const std::string directory = std::string(root) + "/rides";
  History history(directory.c_str());
  assert(history.beginTrack(1000, 1700000000));
  assert(history.appendTrackPoint({1000, 30.0, -95.0, 5.0F, 120.5F, true},
                                  {Phase::Recording, 1000, 1000, 0.0, 5.0F}));
  assert(history.appendTrackPoint({2000, 30.0001, -95.0001, 6.0F, 123.0F, true},
                                  {Phase::Recording, 2000, 2000, 5.5, 6.0F}));
  assert(history.writeTrackSummary({Phase::Paused, 2000, 2100, 5.5, 6.0F}));
  uint32_t id = 0;
  assert(history.finishTrack({Phase::Paused, 2000, 2100, 5.5, 6.0F}, id));
  assert(id == 1);
  History::Entry entry;
  assert(history.readById(1, entry) == History::Result::Found);
  assert(entry.activeMs == 2000 && entry.wallMs == 2100);
  assert(entry.pointCount == 2 && entry.distanceMeters == 6);
  assert(std::abs(entry.maximumSpeedMps - 6.0F) < 0.01F);
  kycycle_ride::TrackPreview preview;
  assert(history.preview(1, preview) == History::Result::Found);
  assert(preview.rawCount == 2 && preview.count == 2);
  assert(preview.hasElevation);
  assert(std::abs(preview.minimumElevationMeters - 120.5F) < 0.01F);
  assert(std::abs(preview.maximumElevationMeters - 123.0F) < 0.01F);
  assert(preview.points[0].altitudeAvailable);
  assert(std::abs(preview.points[0].altitudeMeters - 120.5F) < 0.01F);
  assert(std::abs(preview.points[0].x - 1.0F) < 0.001F);
  assert(std::abs(preview.points[1].x - 0.0F) < 0.001F);
  assert(history.exportTcx(1));
  assert(history.exportFit(1));
  {
    FILE *tcx = std::fopen((directory + "/1.tcx").c_str(), "rb");
    assert(tcx);
    std::string xml;
    char buf[512];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), tcx)) > 0)
      xml.append(buf, n);
    std::fclose(tcx);
    assert(xml.find("<TrainingCenterDatabase") != std::string::npos);
    assert(xml.find("2023-11-14T22:13:20Z") != std::string::npos);
    assert(xml.find("2023-11-14T22:13:21Z") != std::string::npos);
    assert(xml.find("<LatitudeDegrees>30.0000000</LatitudeDegrees>") != std::string::npos);
    assert(xml.find("<LongitudeDegrees>-95.0000000</LongitudeDegrees>") != std::string::npos);
    assert(xml.find("<AltitudeMeters>120.50</AltitudeMeters>") != std::string::npos);
    assert(std::count(xml.begin(), xml.end(), '\n') > 10);
  }
  {
    FILE *fit = std::fopen((directory + "/1.fit").c_str(), "rb");
    assert(fit);
    std::fseek(fit, 0, SEEK_END);
    const long size = std::ftell(fit);
    std::fseek(fit, 0, SEEK_SET);
    std::string bytes(static_cast<size_t>(size), '\0');
    assert(std::fread(&bytes[0], 1, bytes.size(), fit) == bytes.size());
    std::fclose(fit);
    assert(size == 14 + 290 + 21 * 2 + 2);
    assert(static_cast<unsigned char>(bytes[0]) == 14);
    assert(bytes.substr(8, 4) == ".FIT");
    const uint32_t dataSize = static_cast<unsigned char>(bytes[4]) |
                              (static_cast<unsigned char>(bytes[5]) << 8) |
                              (static_cast<unsigned char>(bytes[6]) << 16) |
                              (static_cast<unsigned char>(bytes[7]) << 24);
    assert(dataSize == 290 + 21 * 2);
  }

  assert(history.beginTrack(3000, 1700000100));
  assert(history.appendTrackPoint({3000, 31.0, -96.0, 4.0F},
                                  {Phase::Recording, 1000, 1000, 0.0, 4.0F}));
  assert(history.appendTrackPoint({4000, 31.0001, -96.0001, 5.0F},
                                  {Phase::Recording, 2000, 2000, 4.0, 5.0F}));
  History reopened(directory.c_str());
  uint32_t recovered = 0;
  assert(reopened.recover(1700000999, recovered));
  assert(recovered == 2);
  assert(!reopened.recover(1700000999, recovered));
  History::Entry recoveredEntry;
  assert(reopened.readById(2, recoveredEntry) == History::Result::Found);
  assert(recoveredEntry.pointCount == 2);
  assert(reopened.preview(2, preview) == History::Result::Found);
  assert(preview.rawCount == 2);
  assert(!preview.hasElevation);
  assert(::unlink((directory + "/1.ride").c_str()) == 0);
  assert(::unlink((directory + "/2.ride").c_str()) == 0);
  assert(::unlink((directory + "/1.tcx").c_str()) == 0);
  assert(::unlink((directory + "/1.fit").c_str()) == 0);
  assert(::rmdir(directory.c_str()) == 0);
  assert(::rmdir(root) == 0);
}

static void testSavedHistory() {
  using kycycle_ride::History;
  char root[] = "/tmp/kycycle-history-XXXXXX";
  assert(::mkdtemp(root));
  const std::string directory = std::string(root) + "/rides";
  History history(directory.c_str());
  History::Entry entry;
  assert(history.read(History::Direction::Newest, 0, entry) == History::Result::Empty);
  assert(history.save({Phase::Paused, 61000, 69500, 1610.4, 8.0F}));
  assert(history.save({Phase::Paused, 92000, 96200, 804.8, 7.0F}));
  const std::string pending = directory + "/pending";
  assert(::mkdir(pending.c_str(), 0755) == 0);
  assert(!history.save({Phase::Paused, 1000, 1000, 0, 0}));

  History reopened(directory.c_str());
  assert(reopened.read(History::Direction::Newest, 0, entry) == History::Result::Found);
  assert(entry.id == 2 && entry.activeMs == 92000 && entry.distanceMeters == 805);
  assert(reopened.read(History::Direction::Older, entry.id, entry) == History::Result::Found);
  assert(entry.id == 1 && entry.activeMs == 61000 && entry.distanceMeters == 1610);
  assert(reopened.read(History::Direction::Older, entry.id, entry) == History::Result::Empty);
  assert(reopened.read(History::Direction::Newer, entry.id, entry) == History::Result::Found);
  assert(entry.id == 2);
  assert(::rmdir(pending.c_str()) == 0);
  assert(::unlink((directory + "/1.ride").c_str()) == 0);
  assert(::unlink((directory + "/2.ride").c_str()) == 0);
  assert(::rmdir(directory.c_str()) == 0);
  assert(::rmdir(root) == 0);
}

int main() {
  Recorder r;
  assert(!r.finish(0) && !r.pause(0));
  assert(r.start(1000));
  feed(r,1000,5); feed(r,2000,5); feed(r,2000,5);
  assert(near(r.summary(2000).distanceMeters,5));
  r.observe(sample(1500,99), 2000); // delayed/out-of-order
  assert(near(r.summary(2000).maximumSpeedMps,5));
  r.tick(6000); // stale: no bridge and no auto pause
  assert(r.phase()==Phase::Recording);
  feed(r,6000,5); feed(r,7000,5);
  assert(near(r.summary(7000).distanceMeters,10));
  feed(r,8000,0,false); feed(r,9000,5);
  assert(near(r.summary(9000).distanceMeters,10));

  // One low-speed observation replayed repeatedly cannot initiate auto-pause.
  feed(r,10000,0);
  for (uint32_t t=11000;t<=13000;t+=1000)
    r.observe(sample(10000,0),t);
  assert(r.phase()==Phase::Recording);
  feed(r,14000,0); feed(r,15000,0); feed(r,16000,0); feed(r,17000,0);
  assert(r.phase()==Phase::AutoPaused);
  assert(!r.finish(17000));
  feed(r,18000,5); feed(r,19000,5); feed(r,20000,5);
  assert(r.phase()==Phase::Recording);
  const double before=r.summary(20000).distanceMeters;
  feed(r,21000,5); feed(r,22000,5);
  assert(near(r.summary(22000).distanceMeters,before+5));
  assert(r.pause(22000));
  feed(r,23000,5); feed(r,24000,5);
  assert(r.phase()==Phase::Paused);
  assert(r.finish(25000) && !r.start(26000));
  const auto final=r.summary(27000);
  assert(final.activeMs==18000 && final.wallMs==24000);
  assert(r.resetFinished() && r.phase()==Phase::Idle);
  assert(!r.resetFinished());

  // Disabling auto-pause and invalid/non-finite observations remain bounded.
  r.setAutoPause(false,0);
  assert(r.start(0));
  feed(r,0,0); feed(r,1000,0); feed(r,2000,0); feed(r,3000,0);
  assert(r.phase()==Phase::Recording);
  feed(r,4000,NAN); feed(r,5000,5);
  assert(near(r.summary(5000).distanceMeters,0));

  // A missing epoch between low-speed fixes cannot be credited as continuous
  // stop evidence, even if the gap is short enough for distance integration.
  Recorder gapped;
  assert(gapped.start(0));
  feed(gapped,0,0); feed(gapped,3000,0);
  assert(gapped.phase()==Phase::Recording);
  feed(gapped,4000,0); feed(gapped,5000,0); feed(gapped,6000,0);
  assert(gapped.phase()==Phase::AutoPaused);

  // Receiver delivery can trail capture; UI scheduling must not shift ride time.
  Recorder queued;
  assert(queued.start(1000));
  for (uint32_t at = 1000; at <= 4000; at += 1000)
    queued.observe(sample(at, 0), at + 800);
  assert(queued.phase() == Phase::AutoPaused);
  assert(queued.summary(4800).activeMs == 3000);
  for (uint32_t at = 5000; at <= 7000; at += 1000)
    queued.observe(sample(at, 5), at + 800);
  assert(queued.phase() == Phase::Recording);
  assert(queued.summary(7800).activeMs == 3800);

  // An observation captured before a manual resume must not bridge the pause.
  Recorder resumed;
  assert(resumed.start(1000));
  feed(resumed,1000,5); feed(resumed,2000,5);
  assert(resumed.pause(2000) && resumed.start(5000));
  resumed.observe(sample(4000,5),5000);
  feed(resumed,5000,5);
  assert(near(resumed.summary(5000).distanceMeters,5));
  feed(resumed,6000,5);
  assert(near(resumed.summary(6000).distanceMeters,10));

  // Monotonic uptime wraps after approximately 49 days.
  Recorder wrapped;
  assert(wrapped.start(UINT32_MAX-999));
  feed(wrapped,UINT32_MAX-999,5); feed(wrapped,0,5);
  assert(near(wrapped.summary(0).distanceMeters,5));
  assert(wrapped.summary(0).activeMs==1000);
  testSavedHistory();
  testTrackHistory();
  std::puts("Kycycle standalone recorder: all assertions passed");
}
