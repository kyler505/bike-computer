# Kycycle v0.12 migration (development only)

Kycycle forks Bicino at `7928147bef6564018d394b4d1d8e269d40c4b5a6`.
Keep Bicino's existing hardware abstraction, map format, LVGL, BLE, and
license notices. The exact target is the Waveshare AMOLED 1.75-G, SKU 31264.
Do not flash the plain 1.75 image onto the device as a substitute for the
GNSS variant. No physical board is connected during this milestone.

## Recorder migration

`esp32/lib/kycycle_ride/standalone_ride.hpp` starts the standalone device
recorder port. It uses Bicino's receiver observation model directly, not the
phone data or a second NMEA parser. It tracks active/wall time and integrates
valid consecutive Doppler speed observations, with manual pause/resume, explicit
finish, optional auto-pause/resume, and duplicate, invalid or stale fix
rejection. Recording requires an explicit start. A finished activity cannot be
implicitly replaced.

This module is **not yet wired into the ESP32 runtime or GUI**, does not write
the SD card, and is not production-enabled. It does not replace Bicino's current
phone/watch workout ownership. Follow-ups:

1. Expose an ordered immutable GNSS observation from the receiver to the single
   UI/runtime owner; distinguish it from phone navigation messages.
2. Add an SD-backed append/checkpoint log, recovery, timestamps and activity ID.
   Only acknowledge Finish after a durable commit; prevent reset before saving.
3. Connect the local recorder to start/pause/finish controls and settings,
   enforce device ownership, and preserve the existing recording behavior of
   upstream targets outside Kycycle's opt-in target.
4. Implement the minimalist AMOLED sidebar and map, tap zoom and vertical
   Control Center/data swipes using production LVGL components.
5. Add direct BLE central HR, cadence/speed/power, FIT generation, and verified
   COROS/Strava sync flows.

Host regression check:
```sh
tools/dev-setup
tools/dev-env tools/dev-check --base upstream/main \
  --check esp32-host-ride-automation-policy-and-trace-replay-host-tests
```

The existing v0.11 simulator is an independent prototype, not an emulator
of this fork.

## Build and emulator

The sibling `esp32sim` repository provides a real firmware emulator for the
ordinary 1.75-inch target, not confirmed support for the populated LC76G GPS
variant. Build the ordinary target locally (no flashing) for emulator use:

```sh
cd esp32
python3 tools/build_firmware.py WAVESHARE_AMOLED_175
```

Use the verified build output containing matching bootloader, partitions,
firmware binary and unstripped ELF. Follow esp32sim's
`examples/bicino175/README.md` for setup, bounded run, and live browser
touch testing. Use a newer stable Rust toolchain if supported by the checkout;
Rust 1.93.1 fails on its atomic API, while local 1.96.1 built the emulator.
Never infer device GNSS, touch latency, SD timing, power or BLE radio
qualification from emulator results. Actual GNSS board build target:
`WAVESHARE_AMOLED_175_GNSS`. Flashing requires physical model/serial
verification and upstream's attested upload procedure.

Use only synthetic routes in public Git/test fixtures. Keep personal ride GPX,
credentials, SD images, firmware artifacts and raw capture logs local.
Do not use the upstream hosted backend or release-signing infrastructure for
Kycycle development without a separate configuration.
