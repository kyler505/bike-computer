"""Strava OAuth and activity upload support for the Kycycle relay.

The adapter deliberately keeps Strava's secrets and tokens on the relay.  The
device only ever talks to the relay, and the relay posts the already exported
FIT/TCX file to Strava with the configured OAuth token.
"""

from __future__ import annotations

import html
import json
import re
import secrets
import socket
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Mapping
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode
from urllib.request import HTTPRedirectHandler, Request, build_opener

from .models import RelayError, UploadError, UploadReceipt

DEFAULT_STRAVA_ORIGIN = "https://www.strava.com"
DEFAULT_STRAVA_SCOPE = "activity:write"
MAX_RESPONSE_BYTES = 64 * 1024
_STATE_PATTERN = re.compile(r"[A-Za-z0-9_-]{32,256}")
_ACTIVITY_ID_PATTERN = re.compile(r"[1-9][0-9]{0,19}")


class StravaError(RelayError):
    code = "strava_error"


class StravaNotConnectedError(StravaError):
    code = "strava_not_connected"


class StravaOAuthError(StravaError):
    code = "strava_oauth_error"


@dataclass(frozen=True)
class StravaConfig:
    client_id: str
    client_secret: str
    redirect_uri: str
    api_base: str = DEFAULT_STRAVA_ORIGIN
    scope: str = DEFAULT_STRAVA_SCOPE
    timeout_seconds: float = 12.0
    poll_interval_seconds: float = 2.0
    poll_timeout_seconds: float = 30.0

    def __post_init__(self) -> None:
        if not self.client_id.isascii() or not self.client_id.isdigit() or int(self.client_id) <= 0:
            raise ValueError("Strava client ID must be a positive integer")
        if not self.client_secret:
            raise ValueError("Strava client secret is missing")
        if not self.redirect_uri.startswith(("http://", "https://")):
            raise ValueError("Strava redirect URI must be an http(s) URL")
        if not self.api_base.startswith(("http://", "https://")):
            raise ValueError("Strava API base must be an http(s) URL")
        if not self.scope:
            raise ValueError("Strava OAuth scope is missing")
        if self.timeout_seconds <= 0:
            raise ValueError("Strava request timeout must be positive")
        if self.poll_interval_seconds < 0:
            raise ValueError("Strava poll interval cannot be negative")
        if self.poll_timeout_seconds < 0:
            raise ValueError("Strava poll timeout cannot be negative")

    @property
    def origin(self) -> str:
        return self.api_base.rstrip("/")

    def authorize_url(self, state: str) -> str:
        if _STATE_PATTERN.fullmatch(state) is None:
            raise ValueError("Strava OAuth state is invalid")
        query = urlencode(
            {
                "client_id": self.client_id,
                "redirect_uri": self.redirect_uri,
                "response_type": "code",
                "approval_prompt": "auto",
                "scope": self.scope,
                "state": state,
            }
        )
        return f"{self.origin}/oauth/authorize?{query}"


@dataclass(frozen=True)
class StravaToken:
    access_token: str
    refresh_token: str | None
    expires_at: float | None
    athlete_id: str | None = None
    scope: str | None = None


class _NoRedirectHandler(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


class StravaOAuth:
    """Small fixed-origin Strava OAuth client."""

    def __init__(self, config: StravaConfig) -> None:
        self.config = config
        self._opener = build_opener(_NoRedirectHandler())

    def exchange_code(self, code: str) -> StravaToken:
        if not code:
            raise StravaOAuthError("Strava authorization code is missing")
        return self._token_request(
            {
                "client_id": self.config.client_id,
                "client_secret": self.config.client_secret,
                "code": code,
                "grant_type": "authorization_code",
            }
        )

    def refresh(self, refresh_token: str) -> StravaToken:
        if not refresh_token:
            raise StravaOAuthError("Strava refresh token is missing")
        return self._token_request(
            {
                "client_id": self.config.client_id,
                "client_secret": self.config.client_secret,
                "refresh_token": refresh_token,
                "grant_type": "refresh_token",
            },
            previous_refresh=refresh_token,
        )

    def _token_request(
        self,
        fields: Mapping[str, str],
        *,
        previous_refresh: str | None = None,
    ) -> StravaToken:
        status, _, body = self._request(
            method="POST",
            url=f"{self.config.origin}/oauth/token",
            headers={"Content-Type": "application/x-www-form-urlencoded"},
            body=urlencode(fields).encode("ascii"),
        )
        document = _json_object(body)
        if status < 200 or status >= 300:
            raise StravaOAuthError(
                f"Strava OAuth failed ({status}): {_response_error(document, status)}"
            )
        access_token = document.get("access_token")
        if not isinstance(access_token, str) or not access_token:
            raise StravaOAuthError("Strava OAuth response did not include an access token")
        refresh_token = document.get("refresh_token")
        if not isinstance(refresh_token, str) or not refresh_token:
            refresh_token = previous_refresh
        expires_at = _expires_at(document)
        athlete_id = None
        athlete = document.get("athlete")
        if isinstance(athlete, dict):
            athlete_id = _identifier(athlete.get("id"), athlete.get("id_str"))
        if athlete_id is None:
            athlete_id = _identifier(document.get("athlete_id"), None)
        scope = document.get("scope") if isinstance(document.get("scope"), str) else None
        return StravaToken(
            access_token=access_token,
            refresh_token=refresh_token,
            expires_at=expires_at,
            athlete_id=athlete_id,
            scope=scope,
        )

    def _request(
        self,
        *,
        method: str,
        url: str,
        headers: Mapping[str, str],
        body: bytes | None,
    ) -> tuple[int, Mapping[str, str], bytes]:
        request = Request(url, data=body, method=method, headers=dict(headers))
        try:
            response = self._opener.open(request, timeout=self.config.timeout_seconds)
        except HTTPError as error:
            try:
                payload = error.read(MAX_RESPONSE_BYTES + 1)
                return int(error.code), dict(error.headers.items()), payload
            finally:
                error.close()
        except (URLError, socket.timeout, TimeoutError, OSError) as error:
            raise StravaError(f"Strava is temporarily unavailable: {error}") from error
        try:
            payload = response.read(MAX_RESPONSE_BYTES + 1)
            return int(response.status), dict(response.headers.items()), payload
        finally:
            response.close()


class StravaUploader:
    """Upload a Kycycle export to Strava using the relay's stored OAuth token."""

    name = "strava"

    def __init__(self, config: StravaConfig, store) -> None:
        self.config = config
        self.store = store
        self.oauth = StravaOAuth(config)
        self._opener = build_opener(_NoRedirectHandler())

    def upload(self, ride: Mapping[str, object], payload: bytes) -> UploadReceipt:
        token = self._access_token()
        status, headers, body = self._post_upload(token, ride, payload)
        if status in (401, 403):
            token = self._refresh_token()
            status, headers, body = self._post_upload(token, ride, payload)
        document = _json_object(body)
        if 401 <= status <= 403:
            raise UploadError(f"Strava rejected the access token ({status}); reconnect Strava.")
        if status == 429:
            retry_after = headers.get("Retry-After") or headers.get("retry-after")
            suffix = f" Retry-After: {retry_after}." if retry_after else ""
            raise UploadError(f"Strava rate limit reached.{suffix}")
        activity_id, upload_id = self._upload_answer(document, status)
        if activity_id is not None:
            return UploadReceipt(remote_id=activity_id)
        if upload_id is None:
            raise UploadError(f"Strava upload failed ({status}): {_response_error(document, status)}")
        return self._poll_upload(token, upload_id)

    def _post_upload(
        self,
        access_token: str,
        ride: Mapping[str, object],
        payload: bytes,
    ) -> tuple[int, Mapping[str, str], bytes]:
        filename = str(ride.get("filename") or "ride.fit")
        format_name = str(ride.get("format") or "fit").lower()
        boundary = f"----KycycleRelay{secrets.token_hex(16)}"
        body = _multipart(boundary, filename, format_name, str(ride.get("external_id") or ""), payload)
        return self._request(
            method="POST",
            url=f"{self.config.origin}/api/v3/uploads",
            headers={
                "Authorization": f"Bearer {access_token}",
                "Content-Type": f"multipart/form-data; boundary={boundary}",
            },
            body=body,
        )

    def _poll_upload(self, access_token: str, upload_id: str) -> UploadReceipt:
        deadline = time.monotonic() + self.config.poll_timeout_seconds
        while True:
            status, _, body = self._request(
                method="GET",
                url=f"{self.config.origin}/api/v3/uploads/{upload_id}",
                headers={"Authorization": f"Bearer {access_token}"},
                body=None,
            )
            document = _json_object(body)
            if status in (401, 403):
                raise UploadError("Strava rejected the access token while checking the upload; reconnect Strava.")
            if status == 429:
                raise UploadError("Strava rate limit reached while checking the upload.")
            if status < 200 or status >= 300:
                raise UploadError(
                    f"Strava upload status failed ({status}): {_response_error(document, status)}"
                )
            activity_id, next_upload = self._upload_answer(document, status)
            if activity_id is not None:
                return UploadReceipt(remote_id=activity_id)
            if next_upload is not None:
                upload_id = next_upload
            if time.monotonic() >= deadline:
                raise UploadError(
                    f"Strava accepted upload {upload_id} but is still processing it; "
                    "check Strava before retrying."
                )
            remaining = max(0.0, deadline - time.monotonic())
            delay = min(self.config.poll_interval_seconds, remaining)
            if delay:
                time.sleep(delay)

    def _upload_answer(self, document: dict[str, object], status: int):
        activity_id = _identifier(document.get("activity_id"), None)
        upload_id = _identifier(document.get("id_str"), document.get("id"))
        text = _response_text(document)
        lower_text = text.lower()
        if "duplicate of" in lower_text:
            match = _ACTIVITY_ID_PATTERN.search(lower_text.split("duplicate of", 1)[1])
            if match:
                return match.group(0), upload_id
            raise UploadError("Strava rejected the ride as a duplicate of an existing activity.")
        if status < 200 or status >= 300:
            raise UploadError(f"Strava upload failed ({status}): {_response_error(document, status)}")
        if activity_id is not None:
            return activity_id, upload_id
        if "the created activity has been deleted." in lower_text:
            raise UploadError("The Strava activity created by this upload was deleted.")
        error = str(document.get("error") or "").strip()
        if error:
            raise UploadError(f"Strava upload failed: {error}")
        if upload_id is None:
            raise UploadError("Strava upload response did not include an upload ID.")
        return None, upload_id

    def _access_token(self) -> str:
        token = self.store.get_provider_token("strava")
        if token is None:
            raise StravaNotConnectedError(
                "Strava is not connected. Open the relay UI and click Connect Strava."
            )
        expires_at = token.get("expires_at")
        if expires_at is not None and float(expires_at) <= time.time() + 60:
            return self._refresh_token()
        access_token = token.get("access_token")
        if not access_token:
            raise StravaNotConnectedError("Strava token is incomplete; reconnect Strava.")
        return str(access_token)

    def _refresh_token(self) -> str:
        token = self.store.get_provider_token("strava")
        if token is None:
            raise StravaNotConnectedError("Strava is not connected.")
        refresh_token = token.get("refresh_token")
        if not refresh_token:
            raise StravaNotConnectedError("Strava refresh token is missing; reconnect Strava.")
        refreshed = self.oauth.refresh(str(refresh_token))
        self.store.save_provider_token(
            "strava",
            access_token=refreshed.access_token,
            refresh_token=refreshed.refresh_token or str(refresh_token),
            expires_at=refreshed.expires_at,
            athlete_id=refreshed.athlete_id or token.get("athlete_id"),
            scope=refreshed.scope or token.get("scope"),
        )
        return refreshed.access_token

    def _request(
        self,
        *,
        method: str,
        url: str,
        headers: Mapping[str, str],
        body: bytes | None,
    ) -> tuple[int, Mapping[str, str], bytes]:
        request = Request(url, data=body, method=method, headers=dict(headers))
        try:
            response = self._opener.open(request, timeout=self.config.timeout_seconds)
        except HTTPError as error:
            try:
                payload = error.read(MAX_RESPONSE_BYTES + 1)
                return int(error.code), dict(error.headers.items()), payload
            finally:
                error.close()
        except (URLError, socket.timeout, TimeoutError, OSError) as error:
            raise UploadError(f"Strava is temporarily unavailable: {error}") from error
        try:
            payload = response.read(MAX_RESPONSE_BYTES + 1)
            return int(response.status), dict(response.headers.items()), payload
        finally:
            response.close()


def _multipart(
    boundary: str,
    filename: str,
    format_name: str,
    external_id: str,
    payload: bytes,
) -> bytes:
    safe_filename = Path(filename).name.replace('"', "") or f"ride.{format_name}"
    parts: list[bytes] = []

    def field(name: str, value: str) -> None:
        parts.append(
            (
                f"--{boundary}\r\n"
                f'Content-Disposition: form-data; name="{name}"\r\n\r\n'
                f"{value}\r\n"
            ).encode("utf-8")
        )

    field("data_type", format_name)
    field("external_id", external_id)
    field("name", Path(safe_filename).stem or "Kycycle ride")
    parts.append(
        (
            f"--{boundary}\r\n"
            f'Content-Disposition: form-data; name="file"; filename="{safe_filename}"\r\n'
            "Content-Type: application/octet-stream\r\n\r\n"
        ).encode("utf-8")
        + payload
        + b"\r\n"
    )
    parts.append(f"--{boundary}--\r\n".encode("ascii"))
    return b"".join(parts)


def _json_object(body: bytes) -> dict[str, object]:
    if not body or len(body) > MAX_RESPONSE_BYTES:
        return {}
    try:
        value = json.loads(body.decode("utf-8"))
    except (UnicodeDecodeError, ValueError):
        return {}
    return value if isinstance(value, dict) else {}


def _response_text(document: Mapping[str, object]) -> str:
    values: list[str] = []
    for key in ("error", "status"):
        value = document.get(key)
        if isinstance(value, str):
            values.append(html.unescape(value))
    errors = document.get("errors")
    if isinstance(errors, list):
        for item in errors[:16]:
            if isinstance(item, dict):
                for key in ("code", "field"):
                    value = item.get(key)
                    if isinstance(value, str):
                        values.append(html.unescape(value))
    return " ".join(values)


def _response_error(document: Mapping[str, object], status: int) -> str:
    text = _response_text(document).strip()
    if text:
        return text[:500]
    for key in ("message", "error_description"):
        value = document.get(key)
        if isinstance(value, str) and value:
            return value[:500]
    return f"HTTP {status}"


def _identifier(text: object, number: object) -> str | None:
    for value in (text, number):
        if isinstance(value, str) and _ACTIVITY_ID_PATTERN.fullmatch(value):
            return value
        if isinstance(value, int) and not isinstance(value, bool) and 0 < value < 10**20:
            return str(value)
    return None


def _expires_at(document: Mapping[str, object]) -> float | None:
    value = document.get("expires_at")
    if isinstance(value, (int, float)) and not isinstance(value, bool) and value > 0:
        return float(value)
    expires_in = document.get("expires_in")
    if isinstance(expires_in, (int, float)) and not isinstance(expires_in, bool) and expires_in >= 0:
        return time.time() + float(expires_in)
    return None
