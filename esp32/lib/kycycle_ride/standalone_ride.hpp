// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "../position_source/gnss_motion_policy.hpp"
#include <cmath>
#include <cstdint>

// Device-owned workout state, ported from Kycycle's v0.11 portable session
// semantics onto Bicino's raw receiver sample type. No phone ownership,
// persistence, UI, or task dependencies. A single runtime owner must call it.
namespace kycycle_ride {

enum class Phase { Idle, Recording, Paused, AutoPaused, Finished };

struct Summary {
  Phase phase = Phase::Idle;
  uint32_t activeMs = 0;
  uint32_t wallMs = 0;
  double distanceMeters = 0.0;
  float maximumSpeedMps = 0.0F;
};

class Recorder {
public:
  static constexpr uint32_t kMaximumGapMs = 3500;
  static constexpr uint32_t kPauseMs = 3000;
  static constexpr uint32_t kMaximumPauseEvidenceGapMs = 1500;
  static constexpr uint32_t kResumeMs = 2000;

  Phase phase() const { return phase_; }
  bool autoPauseEnabled() const { return autoPause_; }

  // An idle recorder is started explicitly. An auto/manual pause may be
  // resumed explicitly; a finished activity cannot be implicitly overwritten.
  bool start(uint32_t now) {
    if (phase_ == Phase::Recording || phase_ == Phase::Finished)
      return false;
    if (phase_ == Phase::Idle)
      startedAt_ = now;
    segmentAt_ = now;
    phase_ = Phase::Recording;
    clearEvidence();
    return true;
  }

  bool pause(uint32_t now) {
    if (phase_ != Phase::Recording && phase_ != Phase::AutoPaused)
      return false;
    if (phase_ == Phase::Recording)
      activeMs_ += now - segmentAt_;
    phase_ = Phase::Paused;
    clearEvidence();
    return true;
  }

  // Retains Kycycle's deliberate manual-pause-before-finish interaction.
  bool finish(uint32_t now) {
    if (phase_ != Phase::Paused)
      return false;
    phase_ = Phase::Finished;
    finishedAt_ = now;
    clearEvidence();
    return true;
  }

  // Caller must persist/export a completed activity before discarding it.
  bool resetFinished() {
    if (phase_ != Phase::Finished)
      return false;
    const bool preference = autoPause_;
    *this = Recorder{};
    autoPause_ = preference;
    return true;
  }

  void setAutoPause(bool enabled, uint32_t now) {
    if (autoPause_ == enabled)
      return;
    autoPause_ = enabled;
    haveCandidate_ = false;
    if (!enabled && phase_ == Phase::AutoPaused)
      start(now);
  }

  // Run even if there is no incoming fix. GPS loss is never a stop signal.
  void tick(uint32_t now) {
    if (haveObservation_ && now - lastObservation_ > kMaximumGapMs)
      clearEvidence();
  }

  // Only feed ordered receiver observations, not phone navigation positions.
  // Invalid fixes, stale fixes and gaps break the distance and pause evidence.
  void observe(const gnss_motion::Sample &s, uint32_t now) {
    tick(now);
    if (phase_ != Phase::Recording && phase_ != Phase::AutoPaused)
      return;
    if (now - s.capturedAtMs > kMaximumGapMs ||
        (phase_ == Phase::Recording && s.capturedAtMs - segmentAt_ > UINT32_MAX / 2))
      return; // stale/future or queued before the current recording segment
    if (haveSeen_ && (s.capturedAtMs - lastSeen_ == 0 ||
                      s.capturedAtMs - lastSeen_ > UINT32_MAX / 2))
      return;
    haveSeen_ = true;
    lastSeen_ = s.capturedAtMs;
    if (!s.locationValid || !s.speedValid || !std::isfinite(s.speedKmh) ||
        s.speedKmh < 0 || s.speedKmh > 180 ||
        !std::isfinite(s.latitude) || !std::isfinite(s.longitude) ||
        std::abs(s.latitude) > 90 || std::abs(s.longitude) > 180) {
      clearEvidence();
      return;
    }

    const uint32_t delta = s.capturedAtMs - lastObservation_;
    if (haveObservation_ && delta > kMaximumGapMs)
      clearEvidence();
    else if (haveObservation_ && delta > kMaximumPauseEvidenceGapMs)
      haveCandidate_ = false; // a missed receiver epoch is not continuous stop evidence
    const float speed = s.speedKmh / 3.6F;
    if (phase_ == Phase::Recording) {
      const float filtered = speed < 0.5F ? 0.0F : speed;
      if (haveObservation_)
        distanceMeters_ += (previousSpeed_ + filtered) * 0.5 * delta / 1000.0;
      if (filtered > maxSpeed_) maxSpeed_ = filtered;
      previousSpeed_ = filtered;
    }
    lastObservation_ = s.capturedAtMs;
    haveObservation_ = true;
    if (!autoPause_) return;

    const bool qualifying = phase_ == Phase::Recording ? speed < 0.45F : speed > 0.9F;
    if (!qualifying) {
      haveCandidate_ = false;
      return;
    }
    if (!haveCandidate_) {
      candidateAt_ = s.capturedAtMs;
      haveCandidate_ = true;
      return;
    }
    if (phase_ == Phase::Recording && s.capturedAtMs - candidateAt_ >= kPauseMs) {
      activeMs_ += s.capturedAtMs - segmentAt_;
      phase_ = Phase::AutoPaused;
      clearEvidence();
    } else if (phase_ == Phase::AutoPaused &&
               s.capturedAtMs - candidateAt_ >= kResumeMs) {
      start(s.capturedAtMs);
    }
  }

  Summary summary(uint32_t now) const {
    if (phase_ == Phase::Idle) return {};
    return {phase_,
            activeMs_ + (phase_ == Phase::Recording ? now - segmentAt_ : 0U),
            (phase_ == Phase::Finished ? finishedAt_ : now) - startedAt_,
            distanceMeters_, maxSpeed_};
  }

private:
  void clearEvidence() {
    haveObservation_ = false;
    haveCandidate_ = false;
    previousSpeed_ = 0;
  }

  Phase phase_ = Phase::Idle;
  bool autoPause_ = true;
  bool haveObservation_ = false, haveCandidate_ = false, haveSeen_ = false;
  uint32_t startedAt_ = 0, finishedAt_ = 0, segmentAt_ = 0, activeMs_ = 0;
  uint32_t lastObservation_ = 0, candidateAt_ = 0, lastSeen_ = 0;
  double distanceMeters_ = 0;
  float previousSpeed_ = 0, maxSpeed_ = 0;
};
} // namespace kycycle_ride
