"""Record PlatformIO's fully resolved esptool command for later attestation."""

from __future__ import annotations

import json
import os
import tempfile
from pathlib import Path


FLASH_PLAN_SCHEMA = 2
FLASH_PLAN_FILENAME = "open-bike-flash-plan.json"
FLASH_PLAN_PORT_PLACEHOLDER = "__OPEN_BIKE_UPLOAD_PORT__"
FLASH_PLAN_APP_OFFSET_PLACEHOLDER = "__OPEN_BIKE_APP_OFFSET__"


def _direct_argument(token: object) -> str:
    """Remove shell-only outer quotes from an already-tokenized argument."""
    value = str(token)
    if len(value) >= 2 and value[0] == value[-1] and value[0] in ('"', "'"):
        return value[1:-1]
    return value


def _resolved_path(environment, expression: str) -> str:
    value = _direct_argument(environment.subst(expression))
    return str(Path(value).resolve())


def _normalize_flash_parameters(command: list[str]) -> dict[str, str]:
    """Capture PlatformIO's values and prevent esptool from rewriting images."""
    resolved: dict[str, str] = {}
    for name, option in (
        ("mode", "--flash-mode"),
        ("frequency", "--flash-freq"),
        ("size", "--flash-size"),
    ):
        if command.count(option) != 1:
            raise RuntimeError(
                f"Waveshare upload command must contain one {option} option"
            )
        option_index = command.index(option)
        if option_index + 1 >= len(command):
            raise RuntimeError(
                f"Waveshare upload command is missing the {option} value"
            )
        resolved[name] = command[option_index + 1]
        command[option_index + 1] = "keep"
    return resolved


def require_fresh_final_link(environment) -> None:
    """Retain linker side evidence after the platform resolves PROGNAME."""
    if os.environ.get("OPEN_BIKE_DETERMINISTIC_BUILD") != "1":
        return
    if not environment.subst("$PIOENV").startswith(("WAVESHARE_AMOLED_", "WAVESHARE_EPAPER_397")):
        return
    # In pre: scripts PROGNAME is still "program", not "firmware". Unlike
    # PlatformIO's action hooks, NoCache resolves its target immediately.
    # Run in this post: script so the actual ELF always links and produces
    # firmware.map; object and library nodes remain cacheable.
    environment.NoCache(environment.subst("$BUILD_DIR/${PROGNAME}.elf"))


def _flatten_source_nodes(value):
    """Flatten SCons NodeLists while preserving individual build nodes."""
    if isinstance(value, (str, bytes)) or hasattr(value, "sources"):
        return [value]
    try:
        items = iter(value)
    except TypeError:
        return [value]

    nodes = []
    for item in items:
        nodes.extend(_flatten_source_nodes(item))
    return nodes


def _write_build_commands(
    environment, profile: str, plan_environment, uploader: str
) -> None:
    """Persist exact link and ELF-to-binary commands for fast rebuilds."""
    if os.environ.get("OPEN_BIKE_CAPTURE_BUILD_COMMANDS") != "1":
        return
    project = Path(environment.subst("$PROJECT_DIR")).resolve()
    directory = (
        project / ".pio/open-bike-build/build-commands" / profile
    )
    directory.mkdir(parents=True, exist_ok=True)

    program = environment.get("PIOMAINPROG")
    sources = environment.get("PIOBUILDFILES")
    link_command = None
    if program is not None and sources is not None:
        if isinstance(program, (list, tuple)):
            target_node = program[0] if program else None
        else:
            target_node = program
        source_nodes = _flatten_source_nodes(sources)
        expanded_lines = (
            environment.subst_list(
                "$LINKCOM", target=target_node, source=source_nodes
            )
            if target_node is not None
            else None
        )
        if expanded_lines:
            tokens = []
            for line in expanded_lines:
                for token in line:
                    text = str(token)
                    if text.startswith('-Wl,-Map="') and text.endswith('"'):
                        text = "-Wl,-Map=" + text[len('-Wl,-Map="') : -1]
                    elif len(text) >= 2 and text[0] == text[-1] == '"':
                        text = text[1:-1]
                    if text:
                        tokens.append(text)
            if tokens:
                link_command = tokens

    mcu = environment.BoardConfig().get("build.mcu", "esp32")
    flash_mode = environment.subst("${__get_board_flash_mode(__env__)}")
    flash_frequency = environment.subst("${__get_board_f_image(__env__)}")
    flash_size = environment.BoardConfig().get("upload.flash_size", "4MB")
    firmware_bin = _resolved_path(
        plan_environment, "$BUILD_DIR/${PROGNAME}.bin"
    )
    firmware_elf = _resolved_path(
        plan_environment, "$BUILD_DIR/${PROGNAME}.elf"
    )
    elf2bin_command = [
        uploader,
        "--chip",
        mcu,
        "elf2image",
        "--flash-mode",
        flash_mode,
        "--flash-freq",
        flash_frequency,
        "--flash-size",
        flash_size,
        "-o",
        firmware_bin,
        firmware_elf,
    ]
    payload = {
        "schema": 1,
        "environment": profile,
        "linkCommand": link_command,
        "elf2binCommand": elf2bin_command,
    }
    output = directory / "commands.json"
    temporary_name = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="w",
            encoding="utf-8",
            dir=directory,
            prefix=f".{output.name}.",
            delete=False,
        ) as stream:
            temporary_name = stream.name
            json.dump(payload, stream, sort_keys=True)
            stream.write("\n")
        os.replace(temporary_name, output)
        temporary_name = None
    finally:
        if temporary_name is not None:
            try:
                Path(temporary_name).unlink()
            except OSError:
                pass


def record_flash_plan(environment) -> None:
    """Persist the exact command after PlatformIO has loaded the framework."""
    profile = environment.subst("$PIOENV")
    if not profile.startswith(("WAVESHARE_AMOLED_", "WAVESHARE_EPAPER_397")):
        return

    plan_environment = environment.Clone()
    plan_environment.Replace(UPLOAD_PORT=FLASH_PLAN_PORT_PLACEHOLDER)
    uploader = _resolved_path(plan_environment, "$UPLOADER")
    uploader_flags = plan_environment.get("UPLOADERFLAGS")
    if not isinstance(uploader_flags, (list, tuple)):
        raise RuntimeError(
            "Waveshare upload flags must resolve to an argument list"
        )
    firmware = _resolved_path(
        plan_environment, "$BUILD_DIR/${PROGNAME}.bin"
    )
    command = [uploader]
    command.extend(
        _direct_argument(plan_environment.subst(str(token)))
        for token in uploader_flags
    )
    platformio_app_offset = plan_environment.subst("$ESP32_APP_OFFSET")
    command.extend((FLASH_PLAN_APP_OFFSET_PLACEHOLDER, firmware))
    platformio_flash_parameters = _normalize_flash_parameters(command)

    images: list[dict[str, str]] = []
    for offset, image in environment.get("FLASH_EXTRA_IMAGES", []):
        raw_image_path = plan_environment.subst(str(image))
        resolved_image_path = _resolved_path(
            plan_environment, str(image)
        )
        command = [
            resolved_image_path if token == raw_image_path else token
            for token in command
        ]
        images.append(
            {
                "offset": plan_environment.subst(str(offset)),
                "path": resolved_image_path,
            }
        )
    images.append(
        {
            "offset": FLASH_PLAN_APP_OFFSET_PLACEHOLDER,
            "path": firmware,
        }
    )

    expected_tail = [
        value
        for image in images
        for value in (image["offset"], image["path"])
    ]
    if command[-len(expected_tail) :] != expected_tail:
        raise RuntimeError(
            "Waveshare upload command does not end with its resolved image set"
        )
    if command.count(FLASH_PLAN_PORT_PLACEHOLDER) != 1:
        raise RuntimeError(
            "Waveshare upload command must contain one upload-port placeholder"
        )

    _write_build_commands(environment, profile, plan_environment, uploader)
    plan = {
        "schema": FLASH_PLAN_SCHEMA,
        "environment": profile,
        "uploadPortPlaceholder": FLASH_PLAN_PORT_PLACEHOLDER,
        "uploader": uploader,
        "command": command,
        "platformioFlashParameters": platformio_flash_parameters,
        "platformioAppOffset": platformio_app_offset,
        "images": images,
    }
    output = Path(environment.subst("$BUILD_DIR")) / FLASH_PLAN_FILENAME
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary_name = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="w",
            encoding="utf-8",
            dir=output.parent,
            prefix=f".{output.name}.",
            delete=False,
        ) as stream:
            temporary_name = stream.name
            json.dump(plan, stream, sort_keys=True)
            stream.write("\n")
        os.replace(temporary_name, output)
        temporary_name = None
    finally:
        if temporary_name is not None:
            try:
                Path(temporary_name).unlink()
            except OSError:
                pass


try:
    Import("env")  # type: ignore[name-defined]  # noqa: F821
except NameError:
    pass
else:
    require_fresh_final_link(env)  # type: ignore[name-defined]  # noqa: F821
    record_flash_plan(env)  # type: ignore[name-defined]  # noqa: F821
