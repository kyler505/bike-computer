#!/usr/bin/env bash
set -euo pipefail

readonly DEFAULT_REMOTE_DIR='~/Projects/bike-computer/.pio/build/WAVESHARE_AMOLED_175_GNSS_KYCYCLE'
readonly DEFAULT_PROFILE='WAVESHARE_AMOLED_175_GNSS_KYCYCLE'

remote_dir="${KYCYCLE_HP_BUILD_DIR:-$DEFAULT_REMOTE_DIR}"
profile="${KYCYCLE_HP_PROFILE:-$DEFAULT_PROFILE}"
port="${ESPTOOL_PORT:-}"
dry_run=0
baud="${ESPTOOL_BAUD:-460800}"

usage() {
  cat <<'EOF'
Usage: tools/flash_from_hp.sh [--remote-dir DIR] [--profile NAME] [--port PORT] [--dry-run]

Pull the recorded flash plan and four firmware images from kyler@hp, then
flash a Waveshare ESP32-S3 with local esptool. The default remote build is
~/Projects/bike-computer/.pio/build/WAVESHARE_AMOLED_175_GNSS_KYCYCLE.

Options:
  --remote-dir DIR  Remote build directory (or set KYCYCLE_HP_BUILD_DIR)
  --profile NAME    Expected PlatformIO profile (or set KYCYCLE_HP_PROFILE)
  --port PORT       Explicit /dev/cu.usbmodem* port (or set ESPTOOL_PORT)
  --dry-run         Pull and list images, print the exact command, do not flash
  --help            Show this help

Set ESPTOOL to an esptool executable and ESPTOOL_BAUD to change the local
uploader or baud rate. Without --port, exactly one /dev/cu.usbmodem* device
must be present.
EOF
}

fail() {
  printf 'flash_from_hp: %s\n' "$*" >&2
  exit 1
}

while (($#)); do
  case "$1" in
    --remote-dir)
      (($# >= 2)) || fail '--remote-dir requires a value'
      remote_dir="$2"
      shift 2
      ;;
    --profile)
      (($# >= 2)) || fail '--profile requires a value'
      profile="$2"
      shift 2
      ;;
    --port)
      (($# >= 2)) || fail '--port requires a value'
      port="$2"
      shift 2
      ;;
    --dry-run)
      dry_run=1
      shift
      ;;
    --help|-h)
      usage
      exit 0
      ;;
    *)
      fail "unknown option: $1 (use --help)"
      ;;
  esac
done

[[ -n "$remote_dir" ]] || fail 'remote build directory is empty'
[[ -n "$profile" ]] || fail 'expected profile is empty'
[[ "$baud" =~ ^[0-9]+$ ]] || fail 'ESPTOOL_BAUD must be a positive integer'
(( baud > 0 )) || fail 'ESPTOOL_BAUD must be a positive integer'

case "$remote_dir" in
  '~')
    remote_home="$(ssh -o BatchMode=yes -l kyler hp 'printf "%s" "$HOME"')"
    remote_dir="$remote_home"
    ;;
  '~/'*)
    remote_home="$(ssh -o BatchMode=yes -l kyler hp 'printf "%s" "$HOME"')"
    remote_dir="$remote_home/${remote_dir:2}"
    ;;
  /*)
    ;;
  *)
    remote_home="$(ssh -o BatchMode=yes -l kyler hp 'printf "%s" "$HOME"')"
    remote_dir="$remote_home/$remote_dir"
    ;;
esac
remote_dir="${remote_dir%/}"

command -v scp >/dev/null 2>&1 || fail 'scp is required'
command -v python3 >/dev/null 2>&1 || fail 'python3 is required to read the recorded flash plan'

tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/kycycle-flash.XXXXXX")" || fail 'could not create a temporary directory'
trap 'rm -rf "$tmp_dir"' EXIT
plan_file="$tmp_dir/open-bike-flash-plan.json"
remote_manifest="$tmp_dir/remote-images.tsv"
flash_manifest="$tmp_dir/flash-images.tsv"

printf 'Pulling flash plan from kyler@hp:%s/open-bike-flash-plan.json\n' "$remote_dir"
scp "kyler@hp:${remote_dir}/open-bike-flash-plan.json" "$plan_file"

python3 - "$plan_file" "$profile" >"$remote_manifest" <<'PY'
import json
import sys
from pathlib import PurePosixPath

plan_path, expected_profile = sys.argv[1:]
required = {"bootloader.bin", "partitions.bin", "boot_app0.bin", "firmware.bin"}
with open(plan_path, encoding="utf-8") as stream:
    plan = json.load(stream)
if plan.get("schema") != 2:
    raise SystemExit("unsupported or missing open-bike flash-plan schema")
if plan.get("environment") != expected_profile:
    raise SystemExit(
        f"flash plan profile {plan.get('environment')!r} does not match {expected_profile!r}"
    )
images = plan.get("images")
if not isinstance(images, list):
    raise SystemExit("flash plan has no image list")
seen = set()
for image in images:
    if not isinstance(image, dict):
        raise SystemExit("flash plan contains an invalid image entry")
    path = image.get("path")
    if not isinstance(path, str) or not path.startswith("/"):
        raise SystemExit("flash-plan image path is not absolute")
    if any(ord(char) < 32 for char in path):
        raise SystemExit("flash-plan image path contains a control character")
    name = PurePosixPath(path).name
    if name not in required or name in seen:
        raise SystemExit(f"unexpected or duplicate flash-plan image: {name!r}")
    seen.add(name)
    print(f"{name}\t{path}")
if seen != required:
    raise SystemExit(f"flash plan must contain exactly these images: {sorted(required)}")
PY

while IFS=$'\t' read -r name remote_path; do
  [[ -n "$name" && -n "$remote_path" ]] || continue
  printf 'Pulling %s\n' "$name"
  scp "kyler@hp:${remote_path}" "$tmp_dir/$name"
done <"$remote_manifest"

for name in bootloader.bin partitions.bin boot_app0.bin firmware.bin; do
  [[ -s "$tmp_dir/$name" ]] || fail "missing or empty downloaded image: $name"
done

python3 - "$plan_file" "$tmp_dir/partitions.bin" "$profile" >"$flash_manifest" <<'PY'
import json
import struct
import sys
from pathlib import PurePosixPath

plan_path, partition_path, expected_profile = sys.argv[1:]
APP_OFFSET_PLACEHOLDER = "__OPEN_BIKE_APP_OFFSET__"
required = {"bootloader.bin", "partitions.bin", "boot_app0.bin", "firmware.bin"}
with open(plan_path, encoding="utf-8") as stream:
    plan = json.load(stream)
if plan.get("schema") != 2 or plan.get("environment") != expected_profile:
    raise SystemExit("flash plan schema or profile changed during validation")
images = plan.get("images")
if not isinstance(images, list) or len(images) != len(required):
    raise SystemExit("flash plan does not contain exactly four images")

partition_bytes = open(partition_path, "rb").read()
if len(partition_bytes) < 32 or len(partition_bytes) % 32:
    raise SystemExit("partition table has an invalid size")
app_offsets = []
for position in range(0, len(partition_bytes), 32):
    magic = struct.unpack_from("<H", partition_bytes, position)[0]
    if magic in (0xFFFF, 0xEBEB):
        break
    if magic != 0x50AA:
        raise SystemExit(f"invalid partition-table magic at byte {position}")
    part_type, subtype = partition_bytes[position + 2 : position + 4]
    offset = struct.unpack_from("<I", partition_bytes, position + 4)[0]
    label = partition_bytes[position + 12 : position + 28].split(b"\0", 1)[0]
    if part_type == 0 and subtype == 0x10 and label == b"app0":
        app_offsets.append(offset)
if len(app_offsets) != 1:
    raise SystemExit("partition table must contain exactly one app0 partition")
app_offset = app_offsets[0]
if app_offset < 0x10000 or app_offset % 0x10000:
    raise SystemExit(f"invalid app0 offset in partition table: 0x{app_offset:x}")

platformio_offset = plan.get("platformioAppOffset")
if platformio_offset:
    try:
        expected_offset = int(platformio_offset, 0)
    except (TypeError, ValueError) as error:
        raise SystemExit("invalid platformioAppOffset in flash plan") from error
    if expected_offset != app_offset:
        raise SystemExit(
            f"PlatformIO app offset 0x{expected_offset:x} does not match partition table 0x{app_offset:x}"
        )

seen = set()
for image in images:
    if not isinstance(image, dict):
        raise SystemExit("flash plan contains an invalid image entry")
    path = image.get("path")
    offset = image.get("offset")
    if not isinstance(path, str) or not isinstance(offset, str):
        raise SystemExit("flash plan contains an invalid image path or offset")
    name = PurePosixPath(path).name
    if name not in required or name in seen:
        raise SystemExit(f"unexpected or duplicate flash-plan image: {name!r}")
    seen.add(name)
    if name == "firmware.bin" and offset == APP_OFFSET_PLACEHOLDER:
        flash_offset = app_offset
    else:
        try:
            flash_offset = int(offset, 0)
        except ValueError as error:
            raise SystemExit(f"invalid offset for {name}: {offset!r}") from error
    print(f"0x{flash_offset:04x}\t{name}")
if seen != required:
    raise SystemExit("flash plan is missing one or more required images")
PY

printf '\nDownloaded images:\n'
for name in bootloader.bin partitions.bin boot_app0.bin firmware.bin; do
  ls -lh "$tmp_dir/$name"
  shasum -a 256 "$tmp_dir/$name"
done

if [[ -z "$port" ]]; then
  ports=()
  for candidate in /dev/cu.usbmodem*; do
    [[ -e "$candidate" ]] && ports+=("$candidate")
  done
  case "${#ports[@]}" in
    0) fail 'no /dev/cu.usbmodem* port found; pass --port (dry-run still needs a port to print the exact command)' ;;
    1) port="${ports[0]}" ;;
    *) printf 'multiple USB modem ports found:\n' >&2; printf '  %s\n' "${ports[@]}" >&2; fail 'select one with --port' ;;
  esac
fi
[[ "$port" == /dev/cu.usbmodem* ]] || fail "port must be a /dev/cu.usbmodem* path: $port"

esptool_command=()
if [[ -n "${ESPTOOL:-}" ]]; then
  command -v "$ESPTOOL" >/dev/null 2>&1 || fail "ESPTOOL is not executable or on PATH: $ESPTOOL"
  esptool_command=("$(command -v "$ESPTOOL")")
elif command -v esptool >/dev/null 2>&1; then
  esptool_command=("$(command -v esptool)")
elif command -v esptool.py >/dev/null 2>&1; then
  esptool_command=("$(command -v esptool.py)")
elif (( ! dry_run )); then
  fail 'esptool or esptool.py is required (or set ESPTOOL)'
else
  esptool_command=(esptool)
fi

flash_command=("${esptool_command[@]}" --chip esp32s3 --port "$port" --baud "$baud" --before default-reset --after hard-reset write-flash -z --flash-mode keep --flash-freq keep --flash-size keep)
while IFS=$'\t' read -r offset name; do
  [[ -n "$offset" && -n "$name" ]] || continue
  flash_command+=("$offset" "$tmp_dir/$name")
done <"$flash_manifest"

printf '\nFlash command:\n  '
printf '%q ' "${flash_command[@]}"
printf '\n'
if (( dry_run )); then
  printf 'Dry run complete. esptool was not invoked; no board was written.\n'
  exit 0
fi

[[ -t 0 ]] || fail 'interactive confirmation is required for a real flash'
printf '\nThis writes the downloaded 1.75-GNSS firmware to %s.\n' "$port"
read -r -p 'Type FLASH to continue: ' confirmation
[[ "$confirmation" == FLASH ]] || fail 'flash cancelled'
"${flash_command[@]}"
