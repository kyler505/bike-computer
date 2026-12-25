"""Small standard-library HTTP API for the Kycycle relay."""

from __future__ import annotations

import hmac
import json
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, unquote, urlsplit

from .models import InvalidRideError, RelayError
from .service import RelayService

STATIC_DIR = Path(__file__).with_name("static")


class RequestError(Exception):
    def __init__(self, status: int, code: str, message: str) -> None:
        super().__init__(message)
        self.status = status
        self.code = code
        self.message = message


class RelayHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(
        self,
        address: tuple[str, int],
        service: RelayService,
        *,
        auth_token: str | None = None,
        quiet: bool = False,
    ) -> None:
        self.service = service
        self.auth_token = auth_token
        self.quiet = quiet
        super().__init__(address, RelayRequestHandler)


class RelayRequestHandler(BaseHTTPRequestHandler):
    server_version = "KycycleRelay/0.1"

    @property
    def relay(self) -> RelayHTTPServer:
        return self.server  # type: ignore[return-value]

    def log_message(self, format: str, *args: object) -> None:
        if not self.relay.quiet:
            super().log_message(format, *args)

    def _write_json(self, status: int, payload: object) -> None:
        body = (json.dumps(payload, indent=2, sort_keys=True) + "\n").encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def _error(self, error: RequestError) -> None:
        self._write_json(error.status, {"error": error.code, "message": error.message})

    def _redirect(self, location: str) -> None:
        self.send_response(302)
        self.send_header("Location", location)
        self.send_header("Content-Length", "0")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()

    def _write_static(self, relative: str, content_type: str) -> None:
        try:
            body = (STATIC_DIR / relative).read_bytes()
        except OSError as error:
            raise RequestError(404, "not_found", "asset not found") from error
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def _parts(self) -> tuple[list[str], dict[str, list[str]]]:
        parsed = urlsplit(self.path)
        parts = [unquote(part) for part in parsed.path.split("/") if part]
        return parts, parse_qs(parsed.query, keep_blank_values=True)

    def _authorized(self) -> bool:
        expected = self.relay.auth_token
        if not expected:
            return True
        supplied = self.headers.get("X-Kycycle-Token", "")
        authorization = self.headers.get("Authorization", "")
        if authorization.lower().startswith("bearer "):
            supplied = authorization[7:].strip()
        return hmac.compare_digest(supplied, expected)

    def _read_body(self) -> bytes:
        raw_length = self.headers.get("Content-Length")
        if raw_length is None:
            raise RequestError(411, "length_required", "Content-Length is required")
        try:
            length = int(raw_length)
        except ValueError as error:
            raise RequestError(400, "invalid_length", "Content-Length must be an integer") from error
        if length < 1:
            raise RequestError(400, "empty_body", "request body is empty")
        if length > self.relay.service.config.max_file_bytes:
            raise RequestError(413, "file_too_large", "request body exceeds the relay size limit")
        body = self.rfile.read(length)
        if len(body) != length:
            raise RequestError(400, "truncated_body", "request body ended early")
        return body

    def _filename(self, query: dict[str, list[str]]) -> str:
        filename = self.headers.get("X-Kycycle-Filename")
        if not filename:
            values = query.get("filename")
            filename = values[0] if values else ""
        return filename

    def do_GET(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        try:
            self._handle_get()
        except RequestError as error:
            self._error(error)
        except RelayError as error:
            self._error(RequestError(400, error.code, str(error)))
        except Exception as error:  # pragma: no cover - defensive boundary
            self._error(RequestError(500, "internal_error", str(error) or "internal error"))

    def _handle_get(self) -> None:
        parts, query = self._parts()
        if parts == ["healthz"]:
            self._write_json(200, {"status": "ok", "service": "kycycle-relay"})
            return
        if parts == ["oauth", "strava", "callback"]:
            self._handle_strava_callback(query)
            return
        if not parts or parts == ["index.html"]:
            self._write_static("index.html", "text/html; charset=utf-8")
            return
        if parts == ["static", "styles.css"]:
            self._write_static("styles.css", "text/css; charset=utf-8")
            return
        if parts == ["static", "app.js"]:
            self._write_static("app.js", "application/javascript; charset=utf-8")
            return
        if not self._authorized():
            raise RequestError(401, "unauthorized", "missing or invalid relay token")
        if parts == ["v1"]:
            self._write_json(
                200,
                {
                    "service": "kycycle-relay",
                    "version": 1,
                    "endpoints": {
                        "health": "GET /healthz",
                        "rides": "GET /v1/rides",
                        "upload": "POST /v1/rides?filename=N.FIT",
                        "sync": "POST /v1/sync",
                        "retry": "POST /v1/rides/{id}/retry",
                        "strava_authorize": "GET /v1/strava/authorize",
                        "strava_callback": "GET /oauth/strava/callback",
                    },
                },
            )
            return
        if parts == ["v1", "strava", "authorize"]:
            if not self.relay.service.strava_oauth_configured:
                raise RequestError(400, "strava_not_configured", "Strava OAuth is not configured")
            self._write_json(200, {"url": self.relay.service.strava_authorization_url()})
            return
        if parts == ["v1", "status"]:
            payload = self.relay.service.status()
            payload["auth_required"] = bool(self.relay.auth_token)
            self._write_json(200, payload)
            return
        if parts == ["v1", "rides"]:
            self._write_json(200, {"rides": self.relay.service.list_rides()})
            return
        if len(parts) == 3 and parts[:2] == ["v1", "rides"] and parts[2].isdigit():
            ride = self.relay.service.get_ride(int(parts[2]))
            if ride is None:
                raise RequestError(404, "not_found", "ride not found")
            self._write_json(200, ride)
            return
        raise RequestError(404, "not_found", "endpoint not found")

    def do_POST(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        try:
            self._handle_post()
        except RequestError as error:
            self._error(error)
        except InvalidRideError as error:
            self._error(RequestError(400, error.code, str(error)))
        except RelayError as error:
            self._error(RequestError(400, error.code, str(error)))
        except Exception as error:  # pragma: no cover - defensive boundary
            self._error(RequestError(500, "internal_error", str(error) or "internal error"))

    def _handle_post(self) -> None:
        parts, query = self._parts()
        if not self._authorized():
            raise RequestError(401, "unauthorized", "missing or invalid relay token")
        if parts == ["v1", "rides"]:
            body = self._read_body()
            filename = self._filename(query)
            result = self.relay.service.ingest(filename, body, source="http")
            self._write_json(200 if result["duplicate"] else 201, result)
            return
        if parts == ["v1", "sync"]:
            force = str(query.get("force", ["0"])[0]).lower() in ("1", "true", "yes")
            self._write_json(200, self.relay.service.sync(force=force))
            return
        if parts == ["v1", "strava", "disconnect"]:
            if not self.relay.service.strava_oauth_configured:
                raise RequestError(400, "strava_not_configured", "Strava OAuth is not configured")
            self._write_json(200, {"disconnected": self.relay.service.disconnect_strava()})
            return
        if (
            len(parts) == 4
            and parts[:2] == ["v1", "rides"]
            and parts[2].isdigit()
            and parts[3] == "retry"
        ):
            ride_id = int(parts[2])
            if self.relay.service.get_ride(ride_id) is None:
                raise RequestError(404, "not_found", "ride not found")
            provider = query.get("provider", [None])[0]
            retried = self.relay.service.retry(ride_id=ride_id, provider=provider)
            self._write_json(200, {"retried": retried, "ride_id": ride_id})
            return
        raise RequestError(404, "not_found", "endpoint not found")

    def _handle_strava_callback(self, query: dict[str, list[str]]) -> None:
        if not self.relay.service.strava_oauth_configured:
            self._redirect("/?strava=error&reason=not_configured")
            return
        if query.get("error"):
            self._redirect("/?strava=error&reason=denied")
            return
        code = query.get("code", [""])[0]
        state = query.get("state", [""])[0]
        try:
            self.relay.service.complete_strava_oauth(code, state)
        except RelayError:
            self._redirect("/?strava=error&reason=oauth")
            return
        self._redirect("/?strava=connected")


def create_server(
    host: str,
    port: int,
    service: RelayService,
    *,
    auth_token: str | None = None,
    quiet: bool = False,
) -> RelayHTTPServer:
    return RelayHTTPServer((host, port), service, auth_token=auth_token, quiet=quiet)
