// SPDX-License-Identifier: GPL-3.0-only
#include "../../lib/kycycle_ride/ride_history.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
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
  std::puts("Kycycle standalone recorder: all assertions passed");
}
