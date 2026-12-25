"""Metadata fingerprints and JSON state helpers for persistent build caches.

Content hashing multi-gigabyte toolchain, core and runtime trees on every
build made warm builds minutes long. These helpers record a cheap metadata
fingerprint (path, type, mode, owner, size, inode, timestamps and link text)
for trees that were already fully content-verified. A later build reuses the
verified result only while every metadata field stays identical; any normal
write, replacement, permission change, link change or tree edit changes the
fingerprint and forces the full content verification again. Trees containing
symlinked directories are uncacheable because their target contents are not
covered by their directory-entry metadata.
"""

from __future__ import annotations

import hashlib
import json
import os
import stat
import tempfile
from pathlib import Path
from typing import Sequence


CACHE_JSON_MAX_BYTES = 8 * 1024 * 1024


def _update_metadata(digest: "hashlib._Hash", metadata: os.stat_result) -> None:
    digest.update(
        b"\0".join(
            (
                f"{metadata.st_dev:x}".encode("ascii"),
                f"{metadata.st_ino:x}".encode("ascii"),
                f"{metadata.st_mode:x}".encode("ascii"),
                f"{metadata.st_uid:x}".encode("ascii"),
                f"{metadata.st_gid:x}".encode("ascii"),
                f"{metadata.st_nlink:x}".encode("ascii"),
                f"{metadata.st_size:x}".encode("ascii"),
                f"{metadata.st_mtime_ns:x}".encode("ascii"),
                f"{metadata.st_ctime_ns:x}".encode("ascii"),
            )
        )
    )


def _walk_tree(
    root: Path,
    digest: "hashlib._Hash",
    excluded_directories: frozenset[str],
) -> bool:
    root_text = str(root)
    prefix_length = len(root_text) + 1
    entries: list[
        tuple[str, os.stat_result, str | None, os.stat_result | None]
    ] = []
    stack = [root]
    while stack:
        directory = stack.pop()
        with os.scandir(directory) as iterator:
            for entry in iterator:
                metadata = entry.stat(follow_symlinks=False)
                link_target: str | None = None
                link_metadata: os.stat_result | None = None
                if stat.S_ISLNK(metadata.st_mode):
                    link_target = os.readlink(entry.path)
                    try:
                        link_metadata = os.stat(entry.path)
                    except OSError:
                        link_metadata = None
                    if (
                        link_metadata is not None
                        and stat.S_ISDIR(link_metadata.st_mode)
                    ):
                        return False
                relative = entry.path[prefix_length:].replace(os.sep, "/")
                if (
                    stat.S_ISDIR(metadata.st_mode)
                    and entry.name in excluded_directories
                ):
                    continue
                entries.append(
                    (relative, metadata, link_target, link_metadata)
                )
                if stat.S_ISDIR(metadata.st_mode):
                    stack.append(Path(entry.path))
    entries.sort(key=lambda item: item[0])
    for relative, metadata, link_target, link_metadata in entries:
        encoded = relative.encode("utf-8")
        digest.update(b"E")
        digest.update(len(encoded).to_bytes(4, "big"))
        digest.update(encoded)
        _update_metadata(digest, metadata)
        if link_target is not None:
            target_bytes = link_target.encode("utf-8", errors="surrogateescape")
            digest.update(b"L")
            digest.update(len(target_bytes).to_bytes(4, "big"))
            digest.update(target_bytes)
            if link_metadata is not None:
                _update_metadata(digest, link_metadata)
            else:
                digest.update(b"Tmissing")
    return True


def tree_stat_fingerprint(
    roots: Sequence[tuple[str, Path]],
    *,
    excluded_directories: frozenset[str] = frozenset(),
) -> str | None:
    """Return a safe metadata fingerprint, or None for linked directories."""
    digest = hashlib.sha256()
    for label, root in roots:
        label_bytes = label.encode("utf-8")
        root_bytes = str(root).encode("utf-8", errors="surrogateescape")
        digest.update(b"R")
        digest.update(len(label_bytes).to_bytes(4, "big"))
        digest.update(label_bytes)
        digest.update(len(root_bytes).to_bytes(4, "big"))
        digest.update(root_bytes)
        try:
            metadata = root.lstat()
        except FileNotFoundError:
            digest.update(b"M")
            continue
        _update_metadata(digest, metadata)
        if stat.S_ISLNK(metadata.st_mode):
            target = os.readlink(root).encode("utf-8", errors="surrogateescape")
            digest.update(b"L")
            digest.update(len(target).to_bytes(4, "big"))
            digest.update(target)
            try:
                target_metadata = root.stat()
            except OSError:
                target_metadata = None
            if target_metadata is not None:
                if stat.S_ISDIR(target_metadata.st_mode):
                    return None
                _update_metadata(digest, target_metadata)
            else:
                digest.update(b"Tmissing")
        elif stat.S_ISDIR(metadata.st_mode):
            if not _walk_tree(root, digest, excluded_directories):
                return None
        elif not stat.S_ISREG(metadata.st_mode):
            digest.update(b"X")
    return digest.hexdigest()


def load_cache_json(path: Path) -> dict[str, object] | None:
    """Read a cache JSON object, treating any unsafe/corrupt file as absent."""
    try:
        if path.is_symlink():
            return None
        metadata = path.lstat()
        if (
            not stat.S_ISREG(metadata.st_mode)
            or metadata.st_size > CACHE_JSON_MAX_BYTES
            or (hasattr(os, "getuid") and metadata.st_uid != os.getuid())
            or metadata.st_nlink != 1
        ):
            return None
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, ValueError):
        return None
    return value if isinstance(value, dict) else None


def write_cache_json(path: Path, value: object) -> bool:
    """Atomically write a private cache JSON file; return False when unsafe."""
    parent = path.parent
    try:
        if path.is_symlink() or parent.is_symlink():
            return False
        if not parent.exists():
            parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        if not parent.is_dir():
            return False
        temporary_name: str | None = None
        try:
            with tempfile.NamedTemporaryFile(
                mode="w",
                encoding="utf-8",
                dir=parent,
                prefix=f".{path.name}.",
                delete=False,
            ) as stream:
                temporary_name = stream.name
                json.dump(value, stream, sort_keys=True, separators=(",", ":"))
                stream.write("\n")
                stream.flush()
                os.fsync(stream.fileno())
            os.chmod(temporary_name, 0o600)
            os.replace(temporary_name, path)
            temporary_name = None
            return True
        finally:
            if temporary_name is not None:
                try:
                    Path(temporary_name).unlink()
                except OSError:
                    pass
    except OSError:
        return False
