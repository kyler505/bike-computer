"""Upload provider adapters.

Only mock adapters are enabled in this first relay slice. Real Strava and COROS
adapters can implement the same ``upload`` method once OAuth credentials are
configured.
"""

from __future__ import annotations

from collections.abc import Mapping
from threading import Lock
from typing import Protocol

from .models import UploadError, UploadReceipt


class Uploader(Protocol):
    name: str

    def upload(self, ride: Mapping[str, object], payload: bytes) -> UploadReceipt: ...


class MockUploader:
    """Deterministic local uploader for exercising the queue and retries."""

    def __init__(self, name: str, *, fail_first: bool = False) -> None:
        self.name = name
        self._fail_first = fail_first
        self._attempted: set[str] = set()
        self._lock = Lock()

    def upload(self, ride: Mapping[str, object], payload: bytes) -> UploadReceipt:
        digest = str(ride["sha256"])
        with self._lock:
            if self._fail_first and digest not in self._attempted:
                self._attempted.add(digest)
                raise UploadError(f"{self.name}: mock transient upload failure")
        return UploadReceipt(remote_id=f"mock-{self.name}-{digest[:12]}")
