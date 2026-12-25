import json
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.error import HTTPError
from urllib.parse import parse_qs, urlparse
from urllib.request import HTTPRedirectHandler, Request, build_opener, urlopen

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "relay"))
from kycycle_relay.http_server import create_server  # noqa: E402
from kycycle_relay.models import InvalidRideError  # noqa: E402
from kycycle_relay.service import RelayConfig, RelayService  # noqa: E402
from kycycle_relay.strava import StravaConfig  # noqa: E402

FIT = bytes([14, 0x10, 0x81, 0x08, 0, 0, 0, 0]) + b".FIT" + b"\x00\x00" + b"payload"
TCX = (
    b'<?xml version="1.0" encoding="UTF-8"?>'
    b'<TrainingCenterDatabase xmlns="http://www.garmin.com/xmlschemas/'
    b'TrainingCenterDatabase/v2"><Activities/></TrainingCenterDatabase>'
)


class MockStrava:
    def __init__(self) -> None:
        self.requests = []
        self.upload_posts = []
        self.processing = False
        self.polls = 0
        self.activity_id = 9001
        self.last_upload_id = 500
        owner = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                return

            def do_POST(self):  # noqa: N802
                body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
                owner.requests.append((self.path, dict(self.headers), body))
                if self.path == "/oauth/token":
                    fields = parse_qs(body.decode("ascii"))
                    grant = fields.get("grant_type", [""])[0]
                    if grant == "authorization_code":
                        if fields.get("code") != ["good-code"]:
                            self._json(400, {"error": "invalid_grant"})
                            return
                        self._json(
                            200,
                            {
                                "access_token": "access-1",
                                "refresh_token": "refresh-1",
                                "expires_at": 2_000_000_000,
                                "athlete": {"id": 12345},
                                "scope": "activity:write",
                            },
                        )
                        return
                    if grant == "refresh_token":
                        if fields.get("refresh_token") != ["refresh-1"]:
                            self._json(400, {"error": "invalid_grant"})
                            return
                        self._json(
                            200,
                            {
                                "access_token": "access-2",
                                "refresh_token": "refresh-2",
                                "expires_at": 2_000_000_000,
                                "athlete": {"id": 12345},
                            },
                        )
                        return
                    self._json(400, {"error": "unsupported_grant_type"})
                    return
                if self.path == "/api/v3/uploads":
                    if self.headers.get("Authorization") != "Bearer access-1" and self.headers.get("Authorization") != "Bearer access-2":
                        self._json(401, {"message": "bad token"})
                        return
                    owner.upload_posts.append((dict(self.headers), body))
                    if owner.processing:
                        self._json(
                            201,
                            {
                                "id": 777,
                                "id_str": "777",
                                "external_id": "kycycle-1",
                                "error": None,
                                "status": "Your activity is still being processed.",
                            },
                        )
                    else:
                        self._json(
                            201,
                            {
                                "id": 600,
                                "id_str": "600",
                                "external_id": "kycycle-1",
                                "activity_id": owner.activity_id,
                            },
                        )
                    return
                self._json(404, {"error": "not found"})

            def do_GET(self):  # noqa: N802
                owner.requests.append((self.path, dict(self.headers), b""))
                if self.path == "/api/v3/uploads/777":
                    owner.polls += 1
                    if owner.polls == 1:
                        self._json(
                            200,
                            {
                                "id": 777,
                                "id_str": "777",
                                "error": None,
                                "status": "Your activity is still being processed.",
                            },
                        )
                    else:
                        self._json(
                            200,
                            {
                                "id": 777,
                                "id_str": "777",
                                "activity_id": owner.activity_id,
                                "error": None,
                            },
                        )
                    return
                self._json(404, {"error": "not found"})

            def _json(self, status, payload):
                body = json.dumps(payload).encode("utf-8")
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.base = f"http://127.0.0.1:{self.server.server_address[1]}"

    def close(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=5)

    def config(self, **overrides):
        values = dict(
            client_id="12345",
            client_secret="secret",
            redirect_uri="http://127.0.0.1:8787/oauth/strava/callback",
            api_base=self.base,
            poll_interval_seconds=0.01,
            poll_timeout_seconds=1.0,
        )
        values.update(overrides)
        return StravaConfig(**values)


class StravaAdapterTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.mock = MockStrava()
        self.addCleanup(self.mock.close)
        self.service = RelayService(
            RelayConfig(
                state_dir=Path(self.temp.name) / "state",
                providers=("strava",),
                strava=self.mock.config(),
            )
        )

    def connect(self):
        url = self.service.strava_authorization_url()
        query = parse_qs(urlparse(url).query)
        self.assertEqual(query["scope"], ["activity:write"])
        self.assertEqual(query["redirect_uri"], [self.mock.config().redirect_uri])
        self.service.complete_strava_oauth("good-code", query["state"][0])

    def test_oauth_exchange_and_upload_send_expected_strava_contract(self):
        self.connect()
        status = self.service.status()
        self.assertTrue(status["strava_connected"])
        self.assertEqual(status["strava_athlete_id"], "12345")
        self.assertEqual(status["provider_modes"], {"strava": "strava"})
        self.assertNotIn("access-1", repr(status))
        self.assertNotIn("refresh-1", repr(status))

        self.service.ingest("1.TCX", TCX)
        result = self.service.sync()
        self.assertEqual(result["uploaded"], 1)
        upload = self.service.get_ride(1)["uploads"][0]
        self.assertEqual(upload["status"], "uploaded")
        self.assertEqual(upload["remote_id"], "9001")

        self.assertEqual(len(self.mock.upload_posts), 1)
        headers, body = self.mock.upload_posts[0]
        self.assertEqual(headers["Authorization"], "Bearer access-1")
        self.assertIn("multipart/form-data; boundary=", headers["Content-Type"])
        self.assertIn(b'name="data_type"\r\n\r\ntcx\r\n', body)
        self.assertIn(b'name="external_id"\r\n\r\nkycycle-1-', body)
        self.assertIn(b'name="file"; filename="1.TCX"', body)
        self.assertIn(TCX, body)
        self.assertNotIn(b'name="trainer"', body)
        self.assertNotIn(b'name="commute"', body)

    def test_processing_upload_polls_until_activity_is_ready(self):
        self.connect()
        self.mock.processing = True
        self.service.ingest("1.FIT", FIT)
        result = self.service.sync()
        self.assertEqual(result["uploaded"], 1)
        self.assertEqual(self.mock.polls, 2)
        upload = self.service.get_ride(1)["uploads"][0]
        self.assertEqual(upload["remote_id"], "9001")

    def test_expired_access_token_refreshes_and_persists_refresh_token(self):
        self.service.store.save_provider_token(
            "strava",
            access_token="expired-access",
            refresh_token="refresh-1",
            expires_at=1,
            athlete_id="12345",
        )
        self.service.ingest("1.TCX", TCX)
        result = self.service.sync()
        self.assertEqual(result["uploaded"], 1)
        token = self.service.store.get_provider_token("strava")
        self.assertEqual(token["access_token"], "access-2")
        self.assertEqual(token["refresh_token"], "refresh-2")
        self.assertEqual(self.mock.upload_posts[0][0]["Authorization"], "Bearer access-2")

    def test_reconnect_requires_fresh_state_and_disconnect_removes_token(self):
        self.connect()
        self.assertTrue(self.service.status()["strava_connected"])
        with self.assertRaises(InvalidRideError):
            self.service.complete_strava_oauth("good-code", "bad-state")
        self.assertTrue(self.service.disconnect_strava())
        self.assertFalse(self.service.status()["strava_connected"])
        self.assertIsNone(self.service.store.get_provider_token("strava"))


class StravaHTTPTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.mock = MockStrava()
        self.addCleanup(self.mock.close)
        service = RelayService(
            RelayConfig(
                state_dir=Path(self.temp.name) / "state",
                providers=("strava",),
                strava=self.mock.config(),
            )
        )
        self.server = create_server("127.0.0.1", 0, service, auth_token="relay-token", quiet=True)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.addCleanup(self._stop)
        self.base = f"http://127.0.0.1:{self.server.server_address[1]}"

    def _stop(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=5)

    def test_authorize_and_callback_route(self):
        request = Request(
            self.base + "/v1/strava/authorize",
            headers={"X-Kycycle-Token": "relay-token"},
        )
        with urlopen(request, timeout=5) as response:
            self.assertEqual(response.status, 200)
            payload = json.loads(response.read())
        query = parse_qs(urlparse(payload["url"]).query)
        self.assertEqual(query["client_id"], ["12345"])

        # The callback is intentionally reachable without the relay token,
        # but only with the state issued by /v1/strava/authorize.
        class NoRedirect(HTTPRedirectHandler):
            def redirect_request(self, req, fp, code, msg, headers, newurl):
                return None

        callback = f"{self.base}/oauth/strava/callback?code=good-code&state={query['state'][0]}"
        with self.assertRaises(HTTPError) as context:
            build_opener(NoRedirect()).open(callback, timeout=5)
        self.assertEqual(context.exception.code, 302)
        self.assertEqual(
            context.exception.headers["Location"],
            "/?strava=connected",
        )
        context.exception.close()
        request = Request(
            self.base + "/v1/status",
            headers={"X-Kycycle-Token": "relay-token"},
        )
        with urlopen(request, timeout=5) as response:
            status = json.loads(response.read())
        self.assertTrue(status["strava_connected"])


if __name__ == "__main__":
    unittest.main()
