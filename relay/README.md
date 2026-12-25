# Kycycle upload relay

Self-hosted relay for Kycycle ride exports. This first slice accepts `.FIT` and `.TCX` files, stores them locally, deduplicates by content hash, queues uploads, retries failed uploads, and exposes Strava and COROS provider status.

By default both upload providers are **mock uploaders**, so the queue, retries, and UI can be exercised without credentials. Configure a Strava API application to switch the `strava` provider to the real Strava OAuth and activity-upload adapter. COROS remains a mock provider for now. Device-side upload over Wi-Fi is not wired up yet.

## Requirements

- Python 3.10 or newer.
- No third-party packages. The relay uses only the Python standard library.

## Test the relay

Run the unit and HTTP tests from the repository root:

```sh
cd Kycycle-dev
python3 -m unittest tools.tests.test_kycycle_relay tools.tests.test_kycycle_strava_adapter -v
```

The Strava tests use a local mock Strava HTTP server. They cover OAuth code exchange, multipart upload, activity polling, token refresh, duplicate handling, and the relay HTTP callback.

## Real Strava adapter

1. Create a Strava API application and set its **Authorization Callback Domain** and callback URL to match `KYCYCLE_RELAY_STRAVA_REDIRECT_URI`. For a local Mac run the default is `http://127.0.0.1:8787/oauth/strava/callback`.
2. Set the Strava credentials in the environment and start the relay:

```sh
export KYCYCLE_RELAY_TOKEN='change-me-to-a-long-random-string'
export KYCYCLE_RELAY_STRAVA_CLIENT_ID='123456'
export KYCYCLE_RELAY_STRAVA_CLIENT_SECRET='your-strava-client-secret'
export KYCYCLE_RELAY_STRAVA_REDIRECT_URI='http://127.0.0.1:8787/oauth/strava/callback'
python3 -m kycycle_relay --state-dir /tmp/kycycle-relay-strava \
  --providers strava serve --port 8787 --sync-interval 2
```

3. Open [http://127.0.0.1:8787/](http://127.0.0.1:8787/), enter the relay token if prompted, click **Connect Strava**, and approve the `activity:write` permission. You can also request the authorization URL with curl:

```sh
curl -sS -H "X-Kycycle-Token: $KYCYCLE_RELAY_TOKEN" \
  http://127.0.0.1:8787/v1/strava/authorize | python3 -m json.tool
```

4. Upload a `.FIT` or `.TCX` ride in the UI, or post it through the API, then click **Sync now**. The Strava provider card shows the Strava activity ID, attempts, and any provider error. Refresh or retry failed uploads from the same card.

The relay stores Strava access and refresh tokens in `/data/relay.sqlite3` (or the chosen state directory). The state directory is created with owner-only permissions. Protect and back up that SQLite file and the relay state volume like any other credential storage. Tokens are not exposed by the status API or UI.

Reconnect from the UI after revoking access. To disconnect explicitly:

```sh
curl -sS -X POST -H "X-Kycycle-Token: $KYCYCLE_RELAY_TOKEN" \
  http://127.0.0.1:8787/v1/strava/disconnect | python3 -m json.tool
```

### Test against a local mock without Strava credentials

Use the same flags with `--strava-api-base http://127.0.0.1:<mock-port>` and `--strava-poll-interval 0.05 --strava-poll-timeout 2`. The adapter's unit tests start their own mock server and are the quickest smoke check:

```sh
cd Kycycle-dev
python3 -m unittest tools.tests.test_kycycle_strava_adapter -v
```

For the UI, leave the Strava client ID/secret unset to keep the existing mock provider flow. Set `KYCYCLE_RELAY_PROVIDERS=strava` if you want to test only the Strava adapter.

## Run it locally

From `Kycycle-dev/relay`:

```sh
python3 -m kycycle_relay --state-dir /tmp/kycycle-relay \
  --mock-fail-first strava --retry-delay 2 \
  serve --port 8787 --sync-interval 1
```

This makes Strava fail its first attempt so you can see retry behavior. The relay syncs in the background every second. For a normal run without the mock failure:

```sh
python3 -m kycycle_relay --state-dir /tmp/kycycle-relay serve --port 8787
```

### Local web UI

Open [http://127.0.0.1:8787/](http://127.0.0.1:8787/) after starting the server above.

The web UI lets you:

- drag or choose `.fit` / `.tcx` files to upload them
- filter rides by upload state
- inspect provider state, attempts, remote IDs, errors, and raw ride metadata
- retry one provider or all pending uploads for a ride
- run the queue immediately with **Sync now**

If `KYCYCLE_RELAY_TOKEN` is set, the UI asks for the token and keeps it in browser storage. The health endpoint stays public.

To require authentication, set a token before starting the server:

```sh
export KYCYCLE_RELAY_TOKEN='change-me-to-a-long-random-string'
python3 -m kycycle_relay --state-dir /tmp/kycycle-relay serve --port 8787
```

Include `-H "X-Kycycle-Token: $KYCYCLE_RELAY_TOKEN"` on API requests.

## Test an upload

Use an exported ride from the emulator microSD card or a physical microSD card. The device writes files such as `1.FIT` and `1.TCX` beside the ride file. In another terminal:

```sh
curl -sS http://127.0.0.1:8787/healthz
curl -sS http://127.0.0.1:8787/v1/status
curl -sS http://127.0.0.1:8787/v1/rides

curl -sS -X POST 'http://127.0.0.1:8787/v1/rides?filename=1.FIT' \
  -H 'Content-Type: application/octet-stream' \
  --data-binary @/path/to/1.FIT | python3 -m json.tool

curl -sS http://127.0.0.1:8787/v1/rides | python3 -m json.tool
```

Posting the same bytes again returns `duplicate: true` and does not create another ride or another provider upload. Posting different content creates a new ride.

With `--mock-fail-first strava --retry-delay 2 --sync-interval 1`:

1. The first request creates one ride with Strava and COROS jobs.
2. COROS becomes `uploaded`; Strava becomes `pending` after one failed attempt.
3. After about two seconds, the background worker retries Strava and it becomes `uploaded`.

To force a retry immediately instead of waiting, run:

```sh
curl -sS -X POST 'http://127.0.0.1:8787/v1/sync?force=1' | python3 -m json.tool
```

To reset a failed provider manually:

```sh
curl -sS -X POST 'http://127.0.0.1:8787/v1/rides/1/retry?provider=strava' \
  | python3 -m json.tool
curl -sS -X POST 'http://127.0.0.1:8787/v1/sync' | python3 -m json.tool
```

You can also ingest exported files directly from the command line:

```sh
python3 -m kycycle_relay --state-dir /tmp/kycycle-relay ingest \
  /path/to/1.FIT /path/to/1.TCX --sync
python3 -m kycycle_relay --state-dir /tmp/kycycle-relay list
```

## API

| Method and path | Purpose |
| --- | --- |
| `GET /healthz` | Health check. Public even when auth is enabled. |
| `GET /v1/status` | Provider names, ride count, and upload-state counts. |
| `GET /v1/rides` | List rides and each provider upload state. |
| `GET /v1/rides/{id}` | Read one ride and its upload states. |
| `POST /v1/rides?filename=1.FIT` | Ingest raw `.FIT` or `.TCX` bytes. `X-Kycycle-Filename` is also accepted. |
| `POST /v1/sync` | Process due uploads. Add `?force=1` to ignore retry delays. |
| `POST /v1/rides/{id}/retry?provider=strava` | Reset non-uploaded provider jobs to pending. |
| `GET /v1/strava/authorize` | Return the Strava OAuth URL to open in a browser. |
| `GET /oauth/strava/callback` | Strava OAuth callback; stores the relay token state. |
| `POST /v1/strava/disconnect` | Remove the stored Strava token. |

State and files are stored under the chosen `--state-dir`:

- `relay.sqlite3`: SQLite state.
- `files/`: content-addressed original `.FIT` and `.TCX` files.

Keep the state directory backed up. The default `relay/data/` directory is ignored by Git.

## Current limits

- The Strava provider is a real OAuth/upload adapter when client credentials are configured; COROS is still a mock provider.
- Strava uploads are polled until the activity is ready or the configured timeout expires. Rate limits and duplicate-activity responses surface as provider errors.
- No board-side upload client or Wi-Fi provisioning yet. The API is ready for that client.
- The relay does not parse activity metrics beyond file validation and basic metadata; provider adapters can read the original file when real OAuth is added.

## Docker on opmicro

The `Dockerfile` and `docker-compose.yml` are prepared for deployment to opmicro. This repository has not been deployed there yet. On the host, create a `.env` from `.env.example` and set a real token:

```sh
cd relay
cp .env.example .env
# edit .env, especially KYCYCLE_RELAY_TOKEN
docker compose up -d --build
```

The compose file:

- persists state in the named volume `relay_data` at `/data`
- defaults the host bind to `127.0.0.1:8787`, with `KYCYCLE_RELAY_BIND` available for a reverse proxy or controlled LAN exposure
- passes the token and relay settings through environment variables
- includes a `/healthz` container healthcheck

Back up the `relay_data` volume to preserve SQLite state and uploaded ride files. Do not expose the port publicly without the relay token and a reverse proxy or access layer.
