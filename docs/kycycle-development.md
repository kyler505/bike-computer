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

The Kycycle development profiles feed the recorder from the physical receiver.
While a ride is active, each valid GNSS sample with its timestamp, position and
speed is appended to `/sdcard/kycycle/active.track` (or the simulated history
directory) with fsync, alongside summary snapshots. Saving replaces the journal
atomically with a numbered `KYC3` ride file containing the summary and track.
If the board restarts or loses power mid-ride, the next boot recovers the
active journal into a completed ride. History lists rides, opens a detail view
with a track map, moving time, distance, average and maximum speed, and separates
simulated profiles from real rides. Export writes `N.tcx` and `N.fit` beside the
ride file on microSD. A self-hosted relay under `relay/` can ingest those
exports, deduplicate them, and queue uploads to Strava/COROS. The
relay has a real Strava OAuth/upload adapter when client credentials are
configured; COROS remains a mock provider. Board-side upload and device Wi-Fi
provisioning are not wired up yet. Ordinary Bicino profiles retain
phone/watch workout ownership. Remaining recorder work:

1. Add direct BLE central HR and cadence/speed/power.
2. Connect exported rides to the self-hosted relay and complete the COROS
   provider adapter once API access is available.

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
the pre-ride screen, which checks GPS, microSD free space, selected course, and
battery readiness; **Start Ride** records locally when a microSD card is mounted.
The ride map opens heading-up and shows live GPS speed in mph. Tap the map
to cycle Near, Medium and Far; dragging does not pan the riding map. Swipe
down (or press BOOT) for **Control Center**: toggle the sidebar, switch to
North up, or pause. Hold **Save** after pausing to keep the ride and its track in **History**,
then open a post-ride summary with the track map, moving time, distance, average/max
speed, and quick **Export**, **History**, and **Home** actions.
Swipe up from the map for **Ride Data**, rendered by Bicino's existing ride telemetry
screen and adaptive slot layout. Configure its six secondary slots in **Settings ->
Ride Data**; the layout is stored in Bicino's screen-configuration NVS document.
Use the opposite swipe to return from either page. The ride map shows turn
cues when a GPX course is selected.
**Settings** saves display brightness on the device. **Free Map** follows the
current position with no ride recording or turn prompts, and shows **Waiting
for GPS** without a fix. Swipe down or press BOOT to return Home. Optional
phone pairing still requires on-device confirmation. Existing Bicino profiles
retain the original onboarding and map entry behavior.

### Standalone GPX courses

Put `.gpx` files in `/sdcard/kycycle/routes/` (the card root also works).
From **Ride** choose **Choose Course**, pick a file, then **Start Ride**.
The selected course is drawn in blue on the ride map with the rider position,
distance remaining, next-turn arrow and distance, and **Off course** or
**Arrived** state. Free Map never draws a course. The device stores the
simplified geometry in the existing route overlay; the GPX itself stays on
the card. Up to 256 route points are kept. This is a geometry-based guidance
loop: turn arrows come from bearing changes in the GPX and there are no street
names or voice prompts. The route is not persisted across a device restart yet.
The self-hosted upload relay is available separately under `relay/`
(see `relay/README.md`); no credentials are stored on the device by this
feature. It supports local API/file ingestion, deduplication, retry state,
Strava OAuth/upload, a mock COROS uploader, a local web UI, and a Dockerfile
plus compose file ready for opmicro deployment. Strava tokens live in the
relay's SQLite state directory, not on the device.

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

### Mac pull-and-flash helper

`tools/flash_from_hp.sh` pulls the firmware binaries and recorded flash plan from
the `hp` SSH host. Its default build directory is
`~/Projects/bike-computer/.pio/build/WAVESHARE_AMOLED_175_GNSS_KYCYCLE/`; set
`KYCYCLE_HP_BUILD_DIR` or pass `--remote-dir` to override it. Use `--dry-run`
to pull and list the images and print the esptool command without writing to a
board. Pass `--port /dev/cu.usbmodem...` for an exact dry-run command or when
more than one board is connected.

The helper uses recorded image offsets and resolves the application offset
from the downloaded partition table. It is a manual esptool path, not a
replacement for the build helper's full source and upload attestation. Verify
the physical board and selected port before a real flash.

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
