import json
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from urllib.error import HTTPError
from urllib.request import Request, urlopen

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "relay"))
from kycycle_relay.http_server import create_server  # noqa: E402
from kycycle_relay.models import InvalidRideError  # noqa: E402
from kycycle_relay.service import RelayConfig, RelayService  # noqa: E402


FIT = bytes([14, 0x10, 0x81, 0x08, 0, 0, 0, 0]) + b".FIT" + b"\x00\x00" + b"payload"
TCX = (
    b'<?xml version="1.0" encoding="UTF-8"?>'
    b'<TrainingCenterDatabase xmlns="http://www.garmin.com/xmlschemas/'
    b'TrainingCenterDatabase/v2"><Activities/></TrainingCenterDatabase>'
)


class RelayServiceTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.state_dir = Path(self.temp.name) / "state"

    def config(self, **kwargs) -> RelayConfig:
        return RelayConfig(state_dir=self.state_dir, **kwargs)

    def test_ingest_deduplicates_bytes_and_queues_both_providers(self) -> None:
        service = RelayService(self.config())
        first = service.ingest("1.FIT", FIT)
        self.assertFalse(first["duplicate"])
        ride = first["ride"]
        self.assertEqual(ride["format"], "fit")
        self.assertEqual(ride["source"], "api")
        self.assertEqual([upload["provider"] for upload in ride["uploads"]], ["coros", "strava"])
        self.assertTrue(all(upload["status"] == "pending" for upload in ride["uploads"]))

        second = service.ingest("renamed.FIT", FIT, source="cli")
        self.assertTrue(second["duplicate"])
        self.assertEqual(second["ride"]["id"], ride["id"])
        self.assertEqual(len(service.list_rides()), 1)
        self.assertEqual(len(second["ride"]["uploads"]), 2)

    def test_sync_marks_providers_uploaded_and_persists(self) -> None:
        service = RelayService(self.config())
        service.ingest("rider.TCX", TCX)
        result = service.sync()
        self.assertEqual(result["attempted"], 2)
        self.assertEqual(result["uploaded"], 2)
        self.assertEqual(result["failed"], 0)
        ride = service.get_ride(1)
        uploads = {upload["provider"]: upload for upload in ride["uploads"]}
        for provider in ("strava", "coros"):
            self.assertEqual(uploads[provider]["status"], "uploaded")
            self.assertEqual(uploads[provider]["attempts"], 1)
            self.assertTrue(uploads[provider]["remote_id"].startswith(f"mock-{provider}-"))

        reopened = RelayService(self.config())
        uploads = {upload["provider"]: upload for upload in reopened.get_ride(1)["uploads"]}
        self.assertTrue(all(upload["status"] == "uploaded" for upload in uploads.values()))

    def test_transient_failure_waits_for_retry_schedule(self) -> None:
        service = RelayService(
            self.config(
                providers=("strava", "coros"),
                mock_fail_first=frozenset({"strava"}),
                retry_delay_seconds=30,
                max_attempts=3,
            )
        )
        service.ingest("1.FIT", FIT)
        first = service.sync(now=1000)
        self.assertEqual(first["uploaded"], 1)
        self.assertEqual(first["retrying"], 1)
        uploads = {upload["provider"]: upload for upload in service.get_ride(1)["uploads"]}
        self.assertEqual(uploads["strava"]["status"], "pending")
        self.assertEqual(uploads["strava"]["attempts"], 1)
        self.assertEqual(uploads["strava"]["next_attempt_at"], 1030)

        self.assertEqual(service.sync(now=1001)["attempted"], 0)
        second = service.sync(force=True, now=1001)
        self.assertEqual(second["uploaded"], 1)
        uploads = {upload["provider"]: upload for upload in service.get_ride(1)["uploads"]}
        self.assertEqual(uploads["strava"]["status"], "uploaded")

    def test_exhausted_attempts_need_manual_retry(self) -> None:
        service = RelayService(
            self.config(
                mock_fail_first=frozenset({"strava"}),
                max_attempts=1,
            )
        )
        service.ingest("1.FIT", FIT)
        first = service.sync(now=1000)
        self.assertEqual(first["failed"], 1)
        uploads = {upload["provider"]: upload for upload in service.get_ride(1)["uploads"]}
        self.assertEqual(uploads["strava"]["status"], "failed")
        self.assertIn("mock transient", uploads["strava"]["last_error"])

        self.assertEqual(service.retry(provider="strava"), 1)
        uploads = {upload["provider"]: upload for upload in service.get_ride(1)["uploads"]}
        self.assertEqual(uploads["strava"]["status"], "pending")
        self.assertEqual(uploads["strava"]["attempts"], 0)
        self.assertEqual(service.sync()["uploaded"], 1)

    def test_rejects_bad_files_and_paths(self) -> None:
        service = RelayService(self.config())
        for filename, payload in (
            ("1.gpx", TCX),
            ("../1.TCX", TCX),
            ("empty.TCX", b""),
            ("bad.FIT", b"not a fit"),
            ("bad.TCX", b"<xml/>"),
        ):
            with self.subTest(filename=filename):
                with self.assertRaises(InvalidRideError):
                    service.ingest(filename, payload)

    def test_status_counts_all_upload_states(self) -> None:
        service = RelayService(self.config(mock_fail_first=frozenset({"strava"}), max_attempts=1))
        service.ingest("1.FIT", FIT)
        service.sync(now=1000)
        status = service.status()
        self.assertEqual(status["rides"], 1)
        self.assertEqual(status["uploads"], {"pending": 0, "uploaded": 1, "failed": 1})
        self.assertEqual(status["providers"], ["strava", "coros"])
        self.assertEqual(status["upload_mode"], "mock")


class RelayHTTPTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.service = RelayService(RelayConfig(Path(self.temp.name) / "state"))
        self.server = create_server(
            "127.0.0.1", 0, self.service, auth_token="test-token", quiet=True
        )
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.base = f"http://127.0.0.1:{self.server.server_address[1]}"
        self.addCleanup(self._stop_server)

    def _stop_server(self) -> None:
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=5)

    def request(self, method: str, path: str, *, data: bytes | None = None, headers=None):
        request_headers = {"X-Kycycle-Token": "test-token"}
        request_headers.update(headers or {})
        request = Request(self.base + path, data=data, method=method, headers=request_headers)
        try:
            with urlopen(request, timeout=5) as response:
                return response.status, json.loads(response.read())
        except HTTPError as error:
            try:
                return error.code, json.loads(error.read())
            finally:
                error.close()

    def test_http_ingest_deduplicate_sync_and_retry(self) -> None:
        status, body = self.request("GET", "/healthz")
        # healthz is public even with an auth token configured.
        self.assertEqual(status, 200)

        with urlopen(self.base + "/") as response:
            html = response.read().decode("utf-8")
        self.assertIn("Kycycle Relay", html)
        self.assertIn("Ride queue", html)
        with urlopen(self.base + "/static/app.js") as response:
            script = response.read().decode("utf-8")
        self.assertIn("uploadSelected", script)

        status, status_body = self.request("GET", "/v1/status")
        self.assertEqual(status, 200)
        self.assertTrue(status_body["auth_required"])
        self.assertEqual(status_body["upload_mode"], "mock")

        status, body = self.request("POST", "/v1/rides?filename=1.TCX", data=TCX)
        self.assertEqual(status, 201)
        ride_id = body["ride"]["id"]
        self.assertEqual(body["ride"]["filename"], "1.TCX")

        status, duplicate = self.request("POST", "/v1/rides?filename=copy.TCX", data=TCX)
        self.assertEqual(status, 200)
        self.assertTrue(duplicate["duplicate"])
        self.assertEqual(duplicate["ride"]["id"], ride_id)

        status, rides = self.request("GET", "/v1/rides")
        self.assertEqual(status, 200)
        self.assertEqual(len(rides["rides"]), 1)

        status, sync = self.request("POST", "/v1/sync")
        self.assertEqual(status, 200)
        self.assertEqual(sync["uploaded"], 2)

        status, ride = self.request("GET", f"/v1/rides/{ride_id}")
        self.assertEqual(status, 200)
        self.assertTrue(all(upload["status"] == "uploaded" for upload in ride["uploads"]))

        status, retry = self.request("POST", f"/v1/rides/{ride_id}/retry?provider=strava")
        self.assertEqual(status, 200)
        self.assertEqual(retry["retried"], 0)

    def test_http_rejects_missing_auth_and_invalid_ride(self) -> None:
        request = Request(self.base + "/v1/rides")
        with self.assertRaises(HTTPError) as context:
            urlopen(request, timeout=5)
        self.assertEqual(context.exception.code, 401)
        context.exception.close()

        status, error = self.request("POST", "/v1/rides?filename=1.TCX", data=b"bad")
        self.assertEqual(status, 400)
        self.assertEqual(error["error"], "invalid_ride")

        status, error = self.request("POST", "/v1/rides", data=TCX)
        self.assertEqual(status, 400)
        self.assertIn("filename", error["message"])


if __name__ == "__main__":
    unittest.main()
