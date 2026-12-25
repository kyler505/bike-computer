"""Errors and small value objects shared by the relay."""

from __future__ import annotations

from dataclasses import dataclass


class RelayError(Exception):
    """Base class for relay errors with a stable public code."""

    code = "relay_error"


class InvalidRideError(RelayError):
    code = "invalid_ride"


class UploadError(RelayError):
    code = "upload_failed"


@dataclass(frozen=True)
class UploadReceipt:
    remote_id: str
    status: str = "uploaded"
