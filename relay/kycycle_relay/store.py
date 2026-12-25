"""SQLite state and content-addressed ride files for the relay."""

from __future__ import annotations

import os
import sqlite3
import tempfile
from contextlib import contextmanager
from datetime import datetime, timezone
from pathlib import Path
from typing import Iterator

SCHEMA = """
CREATE TABLE IF NOT EXISTS rides (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    filename TEXT NOT NULL,
    format TEXT NOT NULL,
    sha256 TEXT NOT NULL UNIQUE,
    size INTEGER NOT NULL,
    external_id TEXT NOT NULL,
    source TEXT NOT NULL,
    received_at TEXT NOT NULL,
    stored_path TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS uploads (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    ride_id INTEGER NOT NULL REFERENCES rides(id) ON DELETE CASCADE,
    provider TEXT NOT NULL,
    status TEXT NOT NULL DEFAULT 'pending'
        CHECK (status IN ('pending', 'uploaded', 'failed')),
    attempts INTEGER NOT NULL DEFAULT 0,
    max_attempts INTEGER NOT NULL DEFAULT 3,
    next_attempt_at REAL NOT NULL DEFAULT 0,
    remote_id TEXT,
    last_error TEXT,
    updated_at TEXT NOT NULL,
    UNIQUE (ride_id, provider)
);

CREATE INDEX IF NOT EXISTS uploads_due
    ON uploads (status, next_attempt_at);

CREATE TABLE IF NOT EXISTS provider_tokens (
    provider TEXT PRIMARY KEY,
    access_token TEXT NOT NULL,
    refresh_token TEXT,
    expires_at REAL,
    athlete_id TEXT,
    scope TEXT,
    updated_at TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS oauth_states (
    state TEXT PRIMARY KEY,
    provider TEXT NOT NULL,
    expires_at REAL NOT NULL
);
"""


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="seconds").replace("+00:00", "Z")


class RouteStore:
    def __init__(self, root: Path) -> None:
        self.root = root
        self.files_dir = root / "files"
        self.db_path = root / "relay.sqlite3"
        self.root.mkdir(parents=True, exist_ok=True)
        self.files_dir.mkdir(parents=True, exist_ok=True)
        with self._connection() as connection:
            connection.execute("PRAGMA journal_mode = WAL")
            connection.executescript(SCHEMA)
        for path, mode in ((self.root, 0o700), (self.files_dir, 0o700), (self.db_path, 0o600)):
            try:
                os.chmod(path, mode)
            except OSError:
                pass

    @contextmanager
    def _connection(self) -> Iterator[sqlite3.Connection]:
        connection = sqlite3.connect(self.db_path, timeout=30.0)
        connection.row_factory = sqlite3.Row
        try:
            connection.execute("PRAGMA foreign_keys = ON")
            yield connection
            connection.commit()
        except BaseException:
            connection.rollback()
            raise
        finally:
            connection.close()

    def save_file(self, digest: str, format_name: str, data: bytes) -> str:
        relative = Path("files") / f"{digest}.{format_name}"
        destination = self.root / relative
        if destination.is_file() and destination.stat().st_size == len(data):
            return str(relative)
        fd, temporary = tempfile.mkstemp(prefix=f".{digest}.", suffix=".tmp", dir=self.files_dir)
        try:
            with os.fdopen(fd, "wb") as stream:
                stream.write(data)
                stream.flush()
                os.fsync(stream.fileno())
            os.replace(temporary, destination)
        except BaseException:
            try:
                os.unlink(temporary)
            except OSError:
                pass
            raise
        return str(relative)

    def find_ride_by_sha(self, digest: str) -> dict | None:
        with self._connection() as connection:
            row = connection.execute(
                "SELECT * FROM rides WHERE sha256 = ?", (digest,)
            ).fetchone()
        return dict(row) if row else None

    def add_ride(
        self,
        *,
        filename: str,
        format_name: str,
        digest: str,
        size: int,
        external_id: str,
        source: str,
        stored_path: str,
        providers: tuple[str, ...],
        max_attempts: int,
        received_at: str | None = None,
    ) -> int | None:
        received_at = received_at or utc_now()
        try:
            with self._connection() as connection:
                cursor = connection.execute(
                    """
                    INSERT INTO rides
                        (filename, format, sha256, size, external_id, source, received_at, stored_path)
                    VALUES (?, ?, ?, ?, ?, ?, ?, ?)
                    """,
                    (filename, format_name, digest, size, external_id, source, received_at, stored_path),
                )
                ride_id = int(cursor.lastrowid)
                connection.executemany(
                    """
                    INSERT INTO uploads
                        (ride_id, provider, status, attempts, max_attempts, next_attempt_at, updated_at)
                    VALUES (?, ?, 'pending', 0, ?, 0, ?)
                    """,
                    [(ride_id, provider, max_attempts, received_at) for provider in providers],
                )
                return ride_id
        except sqlite3.IntegrityError:
            return None

    def get_ride(self, ride_id: int) -> dict | None:
        with self._connection() as connection:
            row = connection.execute(
                "SELECT * FROM rides WHERE id = ?", (ride_id,)
            ).fetchone()
            if row is None:
                return None
            uploads = connection.execute(
                """
                SELECT id AS upload_id, provider, status, attempts, max_attempts,
                       next_attempt_at, remote_id, last_error, updated_at
                FROM uploads WHERE ride_id = ? ORDER BY provider
                """,
                (ride_id,),
            ).fetchall()
        result = dict(row)
        result["uploads"] = [dict(upload) for upload in uploads]
        return result

    def list_rides(self) -> list[dict]:
        with self._connection() as connection:
            ride_rows = connection.execute(
                "SELECT * FROM rides ORDER BY id DESC"
            ).fetchall()
            upload_rows = connection.execute(
                """
                SELECT ride_id, id AS upload_id, provider, status, attempts,
                       max_attempts, next_attempt_at, remote_id, last_error, updated_at
                FROM uploads ORDER BY provider
                """
            ).fetchall()
        by_ride: dict[int, list[dict]] = {}
        for upload in upload_rows:
            by_ride.setdefault(int(upload["ride_id"]), []).append(
                {key: upload[key] for key in upload.keys() if key != "ride_id"}
            )
        result = []
        for row in ride_rows:
            ride = dict(row)
            ride["uploads"] = by_ride.get(ride["id"], [])
            result.append(ride)
        return result

    def due_jobs(self, now: float, *, force: bool = False) -> list[dict]:
        clause = "u.status = 'pending'"
        parameters: list[object] = []
        if not force:
            clause += " AND u.next_attempt_at <= ?"
            parameters.append(now)
        with self._connection() as connection:
            rows = connection.execute(
                f"""
                SELECT u.id AS upload_id, u.provider, u.attempts, u.max_attempts,
                       r.id AS ride_id, r.filename, r.format, r.sha256,
                       r.external_id, r.stored_path, r.size
                FROM uploads u
                JOIN rides r ON r.id = u.ride_id
                WHERE {clause}
                ORDER BY u.id
                """,
                parameters,
            ).fetchall()
        return [dict(row) for row in rows]

    def mark_uploaded(self, upload_id: int, remote_id: str) -> None:
        with self._connection() as connection:
            connection.execute(
                """
                UPDATE uploads
                SET status = 'uploaded', attempts = attempts + 1,
                    remote_id = ?, last_error = NULL, next_attempt_at = 0,
                    updated_at = ?
                WHERE id = ?
                """,
                (remote_id, utc_now(), upload_id),
            )

    def mark_upload_failed(
        self,
        upload_id: int,
        error: str,
        *,
        now: float,
        retry_delay_seconds: float,
    ) -> tuple[str, int, int]:
        with self._connection() as connection:
            row = connection.execute(
                "SELECT attempts, max_attempts FROM uploads WHERE id = ?",
                (upload_id,),
            ).fetchone()
            if row is None:
                raise KeyError(upload_id)
            attempts = int(row["attempts"]) + 1
            max_attempts = int(row["max_attempts"])
            status = "failed" if attempts >= max_attempts else "pending"
            next_attempt_at = 0.0 if status == "failed" else now + retry_delay_seconds
            connection.execute(
                """
                UPDATE uploads
                SET status = ?, attempts = ?, next_attempt_at = ?,
                    last_error = ?, updated_at = ?
                WHERE id = ?
                """,
                (status, attempts, next_attempt_at, error[:2000], utc_now(), upload_id),
            )
        return status, attempts, max_attempts

    def save_provider_token(
        self,
        provider: str,
        *,
        access_token: str,
        refresh_token: str | None,
        expires_at: float | None,
        athlete_id: str | None = None,
        scope: str | None = None,
    ) -> None:
        with self._connection() as connection:
            connection.execute(
                """
                INSERT INTO provider_tokens
                    (provider, access_token, refresh_token, expires_at, athlete_id, scope, updated_at)
                VALUES (?, ?, ?, ?, ?, ?, ?)
                ON CONFLICT(provider) DO UPDATE SET
                    access_token = excluded.access_token,
                    refresh_token = excluded.refresh_token,
                    expires_at = excluded.expires_at,
                    athlete_id = excluded.athlete_id,
                    scope = excluded.scope,
                    updated_at = excluded.updated_at
                """,
                (provider, access_token, refresh_token, expires_at, athlete_id, scope, utc_now()),
            )

    def get_provider_token(self, provider: str) -> dict | None:
        with self._connection() as connection:
            row = connection.execute(
                "SELECT * FROM provider_tokens WHERE provider = ?", (provider,)
            ).fetchone()
        return dict(row) if row else None

    def delete_provider_token(self, provider: str) -> bool:
        with self._connection() as connection:
            cursor = connection.execute(
                "DELETE FROM provider_tokens WHERE provider = ?", (provider,)
            )
            return cursor.rowcount > 0

    def save_oauth_state(self, state: str, provider: str, expires_at: float) -> None:
        with self._connection() as connection:
            connection.execute(
                "INSERT INTO oauth_states (state, provider, expires_at) VALUES (?, ?, ?)",
                (state, provider, expires_at),
            )

    def consume_oauth_state(self, state: str, provider: str, *, now: float) -> bool:
        with self._connection() as connection:
            row = connection.execute(
                "SELECT expires_at FROM oauth_states WHERE state = ? AND provider = ?",
                (state, provider),
            ).fetchone()
            connection.execute("DELETE FROM oauth_states WHERE state = ?", (state,))
            return row is not None and float(row["expires_at"]) > now

    def reset_failed(self, ride_id: int | None = None, provider: str | None = None) -> int:
        clauses = ["status != 'uploaded'"]
        parameters: list[object] = [utc_now()]
        if ride_id is not None:
            clauses.append("ride_id = ?")
            parameters.append(ride_id)
        if provider is not None:
            clauses.append("provider = ?")
            parameters.append(provider)
        with self._connection() as connection:
            cursor = connection.execute(
                f"""
                UPDATE uploads
                SET status = 'pending', attempts = 0, next_attempt_at = 0,
                    last_error = NULL, updated_at = ?
                WHERE {' AND '.join(clauses)}
                """,
                parameters,
            )
            return cursor.rowcount
