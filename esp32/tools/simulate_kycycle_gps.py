#!/usr/bin/env python3
"""Replay Golden Gate NMEA into esp32sim or a USB GPS development board."""

import argparse
from datetime import datetime, timezone
from itertools import count
import socket
import sys
import time


def coordinate(value: float, width: int, positive: str, negative: str) -> str:
    degrees = int(abs(value))
    minutes = (abs(value) - degrees) * 60
    return f"{degrees:0{width}d}{minutes:08.5f},{positive if value >= 0 else negative}"


def sentence(body: str) -> bytes:
    checksum = 0
    for byte in body.encode("ascii"):
        checksum ^= byte
    return f"${body}*{checksum:02X}\r\n".encode("ascii")


def fix(index: int, now: datetime) -> bytes:
    # A short out-and-back near the center of the public Golden Gate test tile.
    # Each leg has 24 one-second steps, about 7 m apart at 13.5 knots.
    phase = index % 48
    step = min(phase, 48 - phase)
    course = "350.0" if phase < 24 else "170.0"
    latitude = coordinate(37.8192 + step * 0.000061, 2, "N", "S")
    longitude = coordinate(-122.47816 - step * 0.000013, 3, "E", "W")
    utc = now.strftime("%H%M%S.00")
    date = now.strftime("%d%m%y")
    return (
        sentence(f"GPGGA,{utc},{latitude},{longitude},1,08,0.9,20.0,M,0.0,M,,")
        + sentence(f"GPRMC,{utc},A,{latitude},{longitude},13.5,{course},{date},,,A")
    )


def replay(send, seconds: int | None, wait=time.sleep) -> None:
    deadline = time.monotonic()
    for index in range(seconds) if seconds is not None else count():
        send(fix(index, datetime.now(timezone.utc)))
        deadline += 1
        wait(max(0, deadline - time.monotonic()))


def replay_usb(
    device_name: str | None, device_serial: str | None, seconds: int | None, monitor: bool
) -> None:
    try:
        import serial
    except ImportError as error:
        raise RuntimeError("USB GPS replay requires pyserial") from error

    from device_registry import resolve_device_name
    from resolve_upload_port import resolve_device_port

    if device_name is not None:
        device = resolve_device_name(device_name)
        if device.board_family != "WAVESHARE_AMOLED_175_GNSS":
            raise ValueError("USB GPS replay requires an enrolled Waveshare 1.75-G")
        device_serial = device.serial

    assert device_serial is not None
    port = resolve_device_port(device_serial, timeout_seconds=5).port
    usb = serial.Serial(baudrate=115200, timeout=0.2, write_timeout=2)
    usb.dtr = False
    usb.rts = False
    usb.port = port
    with usb:
        deadline = time.monotonic() + 8
        next_query = 0.0
        while (now := time.monotonic()) < deadline:
            if now >= next_query:
                usb.write(b"\x05")
                next_query = now + 1
            if usb.readline().rstrip() == b"KYCYCLE_USB_GPS_READY 1":
                break
        else:
            raise RuntimeError("Board did not identify as the Kycycle USB GPS profile")
        print(f"Sending simulated GPS fixes over USB to {port} at 1 Hz", flush=True)

        def drain(duration: float) -> None:
            deadline = time.monotonic() + duration
            while (remaining := deadline - time.monotonic()) > 0:
                usb.timeout = min(remaining, 0.2)
                data = usb.read(max(1, min(usb.in_waiting, 4096)))
                if monitor and data:
                    sys.stdout.buffer.write(data)
                    sys.stdout.buffer.flush()

        replay(usb.write, seconds, wait=drain)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    target = parser.add_mutually_exclusive_group()
    target.add_argument("--port", type=int, default=17502, help="loopback UART1 server port")
    target.add_argument("--device-name", help="enrolled 1.75-G nickname for USB replay")
    target.add_argument("--device-serial", help="stable USB serial number for USB replay")
    parser.add_argument("--seconds", type=int, help="stop after this many 1 Hz fixes")
    parser.add_argument("--monitor", action="store_true", help="print board logs during USB replay")
    args = parser.parse_args()
    if args.seconds is not None and args.seconds <= 0:
        parser.error("--seconds must be positive")
    usb = args.device_name is not None or args.device_serial is not None
    if args.monitor and not usb:
        parser.error("--monitor requires a USB device selector")
    try:
        if usb:
            replay_usb(args.device_name, args.device_serial, args.seconds, args.monitor)
        else:
            with socket.create_connection(("127.0.0.1", args.port), timeout=5) as uart:
                print("Sending simulated GPS fixes to UART1 at 1 Hz", flush=True)
                replay(uart.sendall, args.seconds)
    except KeyboardInterrupt:
        return
    except (OSError, RuntimeError, ValueError) as error:
        parser.exit(1, f"GPS replay: {error}\n")


if __name__ == "__main__":
    main()
