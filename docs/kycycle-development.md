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

The Kycycle development profiles feed the recorder from the physical receiver
and save completed ride summaries on microSD. This does not save ride tracks,
export FIT, or recover a recording interrupted before save. Ordinary Bicino
profiles retain phone/watch workout ownership. Remaining recorder work:

1. Add an SD-backed track journal with recovery and GNSS timestamps.
2. Add direct BLE central HR, cadence/speed/power, FIT generation, and verified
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
variant. Kycycle opens Home without a paired phone. Swipe left or right between
**Home**, **History**, **Settings**, and **Free Map**. From Home, **Ride** opens
the pre-ride screen; **Start Ride** records locally when a microSD card is mounted.
The ride map opens heading-up and shows live GPS speed in mph. Tap the map
to cycle Near, Medium and Far; dragging does not pan the riding map. Swipe
down (or press BOOT) for **Control Center**: toggle the sidebar, switch to
North up, or pause. Hold **Save** after pausing to keep a summary in **History**.
Swipe up from the map for **Ride Data** (speed, moving time and distance).
Use the opposite swipe to return from either page. The ride map shows turn
cues only when guidance is available; standalone GPX courses are not yet supported.
**Settings** saves display brightness on the device. **Free Map** follows the
current position with no ride recording or turn prompts, and shows **Waiting
for GPS** without a fix. Swipe down or press BOOT to return Home. Optional
phone pairing still requires on-device confirmation. Existing Bicino profiles
retain the original onboarding and map entry behavior.

Build the Kycycle emulator profile locally. The firmware builder refuses to
flash it to hardware:

```sh
cd esp32
python3 tools/build_firmware.py WAVESHARE_AMOLED_175_KYCYCLE
```

Use the verified build output containing matching bootloader, partitions,
firmware binary and unstripped ELF. Follow esp32sim's
`examples/bicino175/README.md` for setup, bounded run, and live browser
touch testing. To run the Golden Gate Bridge demo, boot with the upstream
Golden Gate virtual SD fixture and pass
`--emulator-arg=--uart1-tcp --emulator-arg=127.0.0.1:17502`. Then run
`python3 esp32/tools/simulate_kycycle_gps.py` from this worktree. Free Map
labels the simulated source; stopping the feed lets the fix expire normally.
The emulator exercises live NMEA parsing and map following, not the LC76G
or its physical I²C connection.

Use a newer stable Rust toolchain if supported by the checkout;
Rust 1.93.1 fails on its atomic API, while local 1.96.1 built the emulator.
Never infer device GNSS, touch latency, SD timing, power or BLE radio
qualification from emulator results. Actual GNSS board build target:
`WAVESHARE_AMOLED_175_GNSS_KYCYCLE`. Flashing requires physical model/serial
verification and upstream's attested upload procedure.

### Indoor GPS on a physical 1.75-G

Use the USB GPS development image when the board cannot see satellites. It uses
the real display, SD card, recorder and NMEA parser, but reads NMEA from the
Mac over USB instead of polling the LC76G. Only this profile accepts USB
GPS input; the normal physical and esp32sim profiles are unchanged.

```sh
cd esp32
python3 tools/build_firmware.py WAVESHARE_AMOLED_175_GNSS_KYCYCLE_USB_GPS \
  --device-name kycycle-175-gnss
python3 tools/simulate_kycycle_gps.py --device-name kycycle-175-gnss
```

The feeder requires `pyserial` and can also locate the board by `--device-serial`.
Close any serial monitor first. The device shows **Simulated GPS** on its maps.
Use `--seconds 15` or Ctrl-C to stop the stream and exercise GPS loss. Simulated
rides are stored separately on the microSD and don't appear in real ride
History. The built-in ride passes through the Golden Gate map fixture; the
matching map needs to be installed separately to see surrounding roads.

Reflash `WAVESHARE_AMOLED_175_GNSS_KYCYCLE` to test the real receiver again.

Use only synthetic routes in public Git/test fixtures. Keep personal ride GPX,
credentials, SD images, firmware artifacts and raw capture logs local.
Do not use the upstream hosted backend or release-signing infrastructure for
Kycycle development without a separate configuration.
