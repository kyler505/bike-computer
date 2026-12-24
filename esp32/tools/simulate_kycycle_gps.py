#!/usr/bin/env python3
"""Send a synthetic ride across the Golden Gate map fixture to esp32sim UART1."""

import argparse
from datetime import datetime, timezone
from itertools import count
import socket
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


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=17502, help="loopback UART1 server port")
    args = parser.parse_args()
    try:
        with socket.create_connection(("127.0.0.1", args.port), timeout=5) as uart:
            print("Sending simulated GPS fixes to UART1 at 1 Hz", flush=True)
            deadline = time.monotonic()
            for index in count():
                uart.sendall(fix(index, datetime.now(timezone.utc)))
                deadline += 1
                time.sleep(max(0, deadline - time.monotonic()))
    except KeyboardInterrupt:
        return
    except OSError as error:
        parser.exit(1, f"Virtual UART1: {error}\n")


if __name__ == "__main__":
    main()
