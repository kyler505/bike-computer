"""Application service for ingesting and uploading Kycycle ride exports."""

from __future__ import annotations

import hashlib
import re
import secrets
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Mapping

from .models import InvalidRideError, UploadError, UploadReceipt
from .providers import MockUploader, Uploader
from .store import RouteStore
from .strava import StravaConfig, StravaOAuth, StravaUploader

STRAVA_OAUTH_STATE_SECONDS = 10 * 60

MAX_FILENAME = 200


@dataclass(frozen=True)
class RelayConfig:
    state_dir: Path
    providers: tuple[str, ...] = ("strava", "coros")
    retry_delay_seconds: float = 10.0
    max_attempts: int = 3
    max_file_bytes: int = 20 * 1024 * 1024
    mock_fail_first: frozenset[str] = field(default_factory=frozenset)
    strava: StravaConfig | None = None

    def __post_init__(self) -> None:
        if not self.providers:
            raise ValueError("at least one provider is required")
        if any(not provider or not re.fullmatch(r"[a-z0-9_-]+", provider) for provider in self.providers):
            raise ValueError("provider names must be lowercase letters, digits, '_' or '-'")
        if self.retry_delay_seconds < 0:
            raise ValueError("retry delay cannot be negative")
        if self.max_attempts < 1:
            raise ValueError("max attempts must be at least one")
        if self.max_file_bytes < 1:
            raise ValueError("max file size must be positive")
        unknown = self.mock_fail_first.difference(self.providers)
        if unknown:
            raise ValueError(f"mock fail providers are not configured: {', '.join(sorted(unknown))}")
        if self.strava is not None:
            if "strava" not in self.providers:
                raise ValueError("strava OAuth is configured but the strava provider is disabled")
            if "strava" in self.mock_fail_first:
                raise ValueError("mock_fail_first cannot include a real Strava provider")


class RelayService:
    def __init__(self, config: RelayConfig) -> None:
        self.config = config
        self.store = RouteStore(config.state_dir)
        self.uploaders: dict[str, Uploader] = {}
        for provider in config.providers:
            if provider == "strava" and config.strava is not None:
                self.uploaders[provider] = StravaUploader(config.strava, self.store)
            else:
                self.uploaders[provider] = MockUploader(
                    provider, fail_first=provider in config.mock_fail_first
                )

    def _validate_filename(self, filename: str) -> tuple[str, str]:
        if not filename or len(filename) > MAX_FILENAME:
            raise InvalidRideError("ride filename is missing or too long")
        if any(character in filename for character in ("/", "\\", "\0")):
            raise InvalidRideError("ride filename must not contain a path")
        if filename in (".", ".."):
            raise InvalidRideError("ride filename is invalid")
        suffix = Path(filename).suffix.lower()
        if suffix not in (".fit", ".tcx"):
            raise InvalidRideError("ride file must have a .fit or .tcx extension")
        return filename, suffix[1:]

    def _validate_payload(self, format_name: str, data: bytes) -> None:
        if not data:
            raise InvalidRideError("ride file is empty")
        if len(data) > self.config.max_file_bytes:
            raise InvalidRideError("ride file exceeds the relay size limit")
        if format_name == "fit":
            if len(data) < 12 or data[0] not in (12, 14) or data[8:12] != b".FIT":
                raise InvalidRideError("ride file does not have a valid FIT header")
        elif format_name == "tcx" and b"TrainingCenterDatabase" not in data:
            raise InvalidRideError("ride file does not contain TCX TrainingCenterDatabase")

    @staticmethod
    def _external_id(filename: str, digest: str) -> str:
        stem = Path(filename).stem
        safe = re.sub(r"[^A-Za-z0-9_-]+", "-", stem).strip("-") or "ride"
        return f"kycycle-{safe}-{digest[:8]}"[:64]

    @staticmethod
    def _public_ride(ride: Mapping[str, object] | None) -> dict | None:
        if ride is None:
            return None
        result = dict(ride)
        result.pop("stored_path", None)
        return result

    def ingest(self, filename: str, data: bytes, *, source: str = "api") -> dict:
        filename, format_name = self._validate_filename(filename)
        self._validate_payload(format_name, data)
        digest = hashlib.sha256(data).hexdigest()
        existing = self.store.find_ride_by_sha(digest)
        if existing is not None:
            stored = self.config.state_dir / existing["stored_path"]
            if not stored.is_file():
                self.store.save_file(digest, format_name, data)
            return {
                "duplicate": True,
                "ride": self._public_ride(self.store.get_ride(existing["id"])),
            }
        stored_path = self.store.save_file(digest, format_name, data)
        ride_id = self.store.add_ride(
            filename=filename,
            format_name=format_name,
            digest=digest,
            size=len(data),
            external_id=self._external_id(filename, digest),
            source=source,
            stored_path=stored_path,
            providers=self.config.providers,
            max_attempts=self.config.max_attempts,
        )
        if ride_id is None:
            existing = self.store.find_ride_by_sha(digest)
            return {
                "duplicate": True,
                "ride": self._public_ride(self.store.get_ride(existing["id"])),
            }
        return {
            "duplicate": False,
            "ride": self._public_ride(self.store.get_ride(ride_id)),
        }

    def list_rides(self) -> list[dict]:
        return [self._public_ride(ride) for ride in self.store.list_rides()]

    def get_ride(self, ride_id: int) -> dict | None:
        return self._public_ride(self.store.get_ride(ride_id))

    @property
    def strava_oauth_configured(self) -> bool:
        return self.config.strava is not None

    def strava_authorization_url(self) -> str:
        if self.config.strava is None:
            raise InvalidRideError("Strava OAuth is not configured")
        state = secrets.token_urlsafe(32)
        self.store.save_oauth_state(
            state, "strava", time.time() + STRAVA_OAUTH_STATE_SECONDS
        )
        return self.config.strava.authorize_url(state)

    def complete_strava_oauth(self, code: str, state: str) -> dict:
        if self.config.strava is None:
            raise InvalidRideError("Strava OAuth is not configured")
        if not state or not self.store.consume_oauth_state(state, "strava", now=time.time()):
            raise InvalidRideError("Strava OAuth state is invalid or expired")
        token = StravaOAuth(self.config.strava).exchange_code(code)
        self.store.save_provider_token(
            "strava",
            access_token=token.access_token,
            refresh_token=token.refresh_token,
            expires_at=token.expires_at,
            athlete_id=token.athlete_id,
            scope=token.scope,
        )
        return {"connected": True, "athlete_id": token.athlete_id}

    def disconnect_strava(self) -> bool:
        if self.config.strava is None:
            raise InvalidRideError("Strava OAuth is not configured")
        return self.store.delete_provider_token("strava")

    def retry(self, *, ride_id: int | None = None, provider: str | None = None) -> int:
        if provider is not None and provider not in self.config.providers:
            raise InvalidRideError(f"unknown provider: {provider}")
        return self.store.reset_failed(ride_id=ride_id, provider=provider)

    def sync(self, *, force: bool = False, now: float | None = None) -> dict:
        timestamp = time.time() if now is None else now
        summary: dict[str, object] = {
            "attempted": 0,
            "uploaded": 0,
            "retrying": 0,
            "failed": 0,
            "results": [],
        }
        for job in self.store.due_jobs(timestamp, force=force):
            summary["attempted"] = int(summary["attempted"]) + 1
            ride_id = int(job["ride_id"])
            provider = str(job["provider"])
            try:
                uploader = self.uploaders[provider]
                payload = (self.config.state_dir / str(job["stored_path"])).read_bytes()
                receipt = uploader.upload(job, payload)
                if not isinstance(receipt, UploadReceipt) or receipt.status != "uploaded":
                    raise UploadError(f"{provider}: uploader returned {receipt!r}")
            except Exception as error:  # Keep one provider failure from stopping the queue.
                message = str(error) or error.__class__.__name__
                status, attempts, max_attempts = self.store.mark_upload_failed(
                    int(job["upload_id"]),
                    message,
                    now=timestamp,
                    retry_delay_seconds=self.config.retry_delay_seconds,
                )
                counter = "failed" if status == "failed" else "retrying"
                summary[counter] = int(summary[counter]) + 1
                summary["results"].append(
                    {
                        "ride_id": ride_id,
                        "provider": provider,
                        "status": status,
                        "attempts": attempts,
                        "max_attempts": max_attempts,
                        "error": message,
                    }
                )
            else:
                self.store.mark_uploaded(int(job["upload_id"]), receipt.remote_id)
                summary["uploaded"] = int(summary["uploaded"]) + 1
                summary["results"].append(
                    {
                        "ride_id": ride_id,
                        "provider": provider,
                        "status": "uploaded",
                        "remote_id": receipt.remote_id,
                    }
                )
        return summary

    def status(self) -> dict:
        rides = self.list_rides()
        counts = {"pending": 0, "uploaded": 0, "failed": 0}
        for ride in rides:
            for upload in ride["uploads"]:
                status = upload["status"]
                counts[status] = counts.get(status, 0) + 1
        provider_modes = {
            provider: "strava" if provider == "strava" and self.config.strava else "mock"
            for provider in self.config.providers
        }
        if all(mode == "mock" for mode in provider_modes.values()):
            upload_mode = "mock"
        elif any(mode == "mock" for mode in provider_modes.values()):
            upload_mode = "mixed"
        else:
            upload_mode = "live"
        token = self.store.get_provider_token("strava") if self.config.strava else None
        return {
            "providers": list(self.config.providers),
            "provider_modes": provider_modes,
            "upload_mode": upload_mode,
            "rides": len(rides),
            "uploads": counts,
            "state_dir": str(self.config.state_dir),
            "mock_fail_first": sorted(self.config.mock_fail_first),
            "strava_oauth_configured": self.config.strava is not None,
            "strava_connected": token is not None,
            "strava_athlete_id": token.get("athlete_id") if token else None,
        }
