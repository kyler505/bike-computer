"""Command-line entry points for the Kycycle upload relay."""

from __future__ import annotations

import argparse
import json
import os
import sys
import threading
from pathlib import Path

from .http_server import create_server
from .models import RelayError
from .service import RelayConfig, RelayService
from .strava import StravaConfig


def _csv(value: str) -> tuple[str, ...]:
    return tuple(item.strip().lower() for item in value.split(",") if item.strip())


def _dump(payload: object) -> None:
    print(json.dumps(payload, indent=2, sort_keys=True))


def _service(args: argparse.Namespace) -> RelayService:
    strava = None
    client_id = (args.strava_client_id or "").strip()
    client_secret = (args.strava_client_secret or "").strip()
    if client_id or client_secret:
        if not client_id or not client_secret:
            raise ValueError("Strava client ID and client secret must be provided together")
        strava = StravaConfig(
            client_id=client_id,
            client_secret=client_secret,
            redirect_uri=args.strava_redirect_uri,
            api_base=args.strava_api_base,
            scope=args.strava_scope,
            poll_interval_seconds=args.strava_poll_interval,
            poll_timeout_seconds=args.strava_poll_timeout,
        )
    config = RelayConfig(
        state_dir=Path(args.state_dir).expanduser(),
        providers=_csv(args.providers),
        retry_delay_seconds=args.retry_delay,
        max_attempts=args.max_attempts,
        max_file_bytes=int(args.max_file_mb * 1024 * 1024),
        mock_fail_first=frozenset(_csv(args.mock_fail_first)),
        strava=strava,
    )
    return RelayService(config)


def _sync_loop(service: RelayService, interval: float, stop: threading.Event) -> threading.Thread:
    def loop() -> None:
        while not stop.wait(interval):
            try:
                service.sync()
            except Exception as error:  # Keep the server alive if a provider is unhealthy.
                print(f"relay sync error: {error}", file=sys.stderr, flush=True)

    thread = threading.Thread(target=loop, name="kycycle-relay-sync", daemon=True)
    thread.start()
    return thread


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Kycycle self-hosted ride upload relay")
    parser.add_argument(
        "--state-dir",
        default=os.environ.get("KYCYCLE_RELAY_STATE_DIR")
        or str(Path(__file__).resolve().parents[1] / "data"),
    )
    parser.add_argument(
        "--providers",
        default=os.environ.get("KYCYCLE_RELAY_PROVIDERS") or "strava,coros",
        help="comma-separated provider names",
    )
    parser.add_argument(
        "--mock-fail-first",
        default=os.environ.get("KYCYCLE_RELAY_MOCK_FAIL_FIRST") or "",
        help="comma-separated mock providers that fail their first upload attempt",
    )
    parser.add_argument(
        "--retry-delay",
        type=float,
        default=float(os.environ.get("KYCYCLE_RELAY_RETRY_DELAY", "10")),
        help="seconds before a retry becomes due",
    )
    parser.add_argument(
        "--max-attempts", type=int, default=int(os.environ.get("KYCYCLE_RELAY_MAX_ATTEMPTS", "3"))
    )
    parser.add_argument(
        "--max-file-mb", type=float, default=float(os.environ.get("KYCYCLE_RELAY_MAX_FILE_MB", "20"))
    )
    parser.add_argument(
        "--strava-client-id",
        default=os.environ.get("KYCYCLE_RELAY_STRAVA_CLIENT_ID") or "",
        help="Strava API application client ID; enables the real Strava adapter",
    )
    parser.add_argument(
        "--strava-client-secret",
        default=os.environ.get("KYCYCLE_RELAY_STRAVA_CLIENT_SECRET") or "",
        help="Strava API application client secret",
    )
    parser.add_argument(
        "--strava-redirect-uri",
        default=os.environ.get("KYCYCLE_RELAY_STRAVA_REDIRECT_URI")
        or "http://127.0.0.1:8787/oauth/strava/callback",
        help="Strava OAuth callback URL registered for the relay",
    )
    parser.add_argument(
        "--strava-api-base",
        default=os.environ.get("KYCYCLE_RELAY_STRAVA_API_BASE") or "https://www.strava.com",
        help="Strava origin; override only for local mock testing",
    )
    parser.add_argument(
        "--strava-scope",
        default=os.environ.get("KYCYCLE_RELAY_STRAVA_SCOPE") or "activity:write",
        help="OAuth scope requested for Strava uploads",
    )
    parser.add_argument(
        "--strava-poll-interval",
        type=float,
        default=float(os.environ.get("KYCYCLE_RELAY_STRAVA_POLL_INTERVAL", "2")),
        help="seconds between Strava upload status checks",
    )
    parser.add_argument(
        "--strava-poll-timeout",
        type=float,
        default=float(os.environ.get("KYCYCLE_RELAY_STRAVA_POLL_TIMEOUT", "30")),
        help="seconds to wait for a Strava upload to become an activity",
    )

    commands = parser.add_subparsers(dest="command", required=True)
    serve = commands.add_parser("serve", help="run the HTTP API")
    serve.add_argument("--host", default=os.environ.get("KYCYCLE_RELAY_HOST") or "127.0.0.1")
    serve.add_argument("--port", type=int, default=int(os.environ.get("KYCYCLE_RELAY_PORT", "8787")))
    serve.add_argument(
        "--auth-token",
        default=os.environ.get("KYCYCLE_RELAY_TOKEN") or None,
        help="optional bearer token; defaults to KYCYCLE_RELAY_TOKEN",
    )
    serve.add_argument(
        "--sync-interval",
        type=float,
        default=float(os.environ.get("KYCYCLE_RELAY_SYNC_INTERVAL", "5")),
        help="background sync interval; 0 disables it",
    )
    serve.add_argument("--quiet", action="store_true", help="suppress per-request access logs")

    ingest = commands.add_parser("ingest", help="add exported .FIT or .TCX files")
    ingest.add_argument("paths", nargs="+")
    ingest.add_argument("--sync", action="store_true", help="process due uploads after ingesting")

    sync = commands.add_parser("sync", help="upload due rides with mock providers")
    sync.add_argument("--force", action="store_true", help="ignore retry delays for testing")

    retry = commands.add_parser("retry", help="reset failed or waiting uploads to pending")
    retry.add_argument("--ride-id", type=int)
    retry.add_argument("--provider", choices=["strava", "coros"])

    commands.add_parser("list", help="print rides and provider status")
    commands.add_parser("status", help="print relay counts")
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        service = _service(args)
        if args.command == "serve":
            server = create_server(
                args.host,
                args.port,
                service,
                auth_token=args.auth_token,
                quiet=args.quiet,
            )
            stop = threading.Event()
            if args.sync_interval > 0:
                _sync_loop(service, args.sync_interval, stop)
            host, port = server.server_address[:2]
            print(f"Kycycle relay listening on http://{host}:{port}", flush=True)
            try:
                server.serve_forever()
            except KeyboardInterrupt:
                pass
            finally:
                stop.set()
                server.server_close()
            return 0
        if args.command == "ingest":
            results = []
            for raw_path in args.paths:
                path = Path(raw_path).expanduser()
                try:
                    result = service.ingest(path.name, path.read_bytes(), source="cli")
                except (OSError, RelayError) as error:
                    results.append({"path": str(path), "error": str(error)})
                    continue
                results.append(
                    {
                        "path": str(path),
                        "duplicate": result["duplicate"],
                        "ride": result["ride"],
                    }
                )
            payload: object = {"ingested": results}
            if args.sync:
                payload = {"ingested": results, "sync": service.sync()}
            _dump(payload)
            return 0 if all("error" not in item for item in results) else 1
        if args.command == "sync":
            _dump(service.sync(force=args.force))
            return 0
        if args.command == "retry":
            if args.provider is not None and args.provider not in service.config.providers:
                parser.error(f"provider {args.provider} is not configured")
            _dump({"retried": service.retry(ride_id=args.ride_id, provider=args.provider)})
            return 0
        if args.command == "list":
            _dump({"rides": service.list_rides()})
            return 0
        if args.command == "status":
            _dump(service.status())
            return 0
    except (ValueError, RelayError) as error:
        parser.error(str(error))
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
