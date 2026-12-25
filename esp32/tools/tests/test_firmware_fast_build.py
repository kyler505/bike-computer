import json
import os
import tempfile
import unittest
from pathlib import Path

from firmware_fast_build import (
    create_fast_build_cache,
    ensure_metadata_identity_files,
    execute_fast_build,
    load_fast_build_cache,
    plan_fast_build,
    refresh_fast_build_cache,
)


class FastBuildTests(unittest.TestCase):
    def make_project(self, root: Path) -> tuple[Path, Path, Path]:
        project = root / "esp32"
        (project / "src").mkdir(parents=True)
        (project / "include").mkdir()
        (project / "lib").mkdir()
        (project / "src/main.c").write_text("int main(void) { return 0; }\n")
        (project / "include/config.h").write_text("#define VALUE 1\n")
        (project / "lib/other.c").write_text("int other(void) { return 1; }\n")
        (project / "notes.txt").write_text("notes\n")
        build = project / ".pio/build/TEST"
        build.mkdir(parents=True)
        compile_commands = project / "compile_commands.json"
        dep_main = build / "main.c.d"
        dep_other = build / "other.c.d"
        dep_main.write_text(
            ".pio/build/TEST/main.c.o: src/main.c include/config.h \\\n"
            "  .pio/open-bike-build/platformio/TEST/packages/header.h\n"
        )
        dep_other.write_text(
            ".pio/build/TEST/other.c.o: lib/other.c \\\n"
            "  include/config.h\n"
        )
        compile_commands.write_text(
            json.dumps(
                [
                    {
                        "directory": str(project),
                        "file": "src/main.c",
                        "output": ".pio/build/TEST/main.c.o",
                        "command": f"{root}/compile.sh src/main.c .pio/build/TEST/main.c.o",
                    },
                    {
                        "directory": str(project),
                        "file": "lib/other.c",
                        "output": ".pio/build/TEST/other.c.o",
                        "command": f"{root}/compile.sh lib/other.c .pio/build/TEST/other.c.o",
                    },
                ]
            )
        )
        commands = project / ".pio/open-bike-build/build-commands/TEST/commands.json"
        commands.parent.mkdir(parents=True)
        commands.write_text(
            json.dumps(
                {
                    "schema": 1,
                    "environment": "TEST",
                    "linkCommand": [
                        f"{root}/link.sh",
                        '-Wl,-Map=".pio/build/TEST/firmware.map"',
                    ],
                    "elf2binCommand": [
                        f"{root}/elf2bin.sh",
                        ".pio/build/TEST/firmware.elf",
                        ".pio/build/TEST/firmware.bin",
                    ],
                }
            )
        )
        return project, compile_commands, commands

    def make_scripts(self, root: Path) -> None:
        compile_script = root / "compile.sh"
        compile_script.write_text(
            "#!/bin/sh\n"
            "set -eu\n"
            "mkdir -p \"$(dirname \"$2\")\"\n"
            "printf 'compiled:%s:%s\\n' \"$1\" \"$(cat include/config.h)\" > \"$2\"\n"
        )
        link_script = root / "link.sh"
        link_script.write_text(
            "#!/bin/sh\n"
            "set -eu\n"
            "mkdir -p .pio/build/TEST\n"
            "printf 'elf\\n' > .pio/build/TEST/firmware.elf\n"
        )
        elf2bin_script = root / "elf2bin.sh"
        elf2bin_script.write_text(
            "#!/bin/sh\n"
            "set -eu\n"
            "cp \"$1\" \"$2\"\n"
        )
        for script in (compile_script, link_script, elf2bin_script):
            script.chmod(0o755)

    def test_selects_objects_by_source_and_header_dependencies(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            project, compile_commands, commands = self.make_project(root)
            self.make_scripts(root)
            binding = {"coreRequestKey": "r", "coreInputKey": "i"}
            self.assertTrue(
                create_fast_build_cache(
                    project,
                    "TEST",
                    binding,
                    "store-1",
                    compile_commands,
                    commands,
                )
            )
            index = load_fast_build_cache(project, "TEST", binding, "store-1")
            self.assertIsNotNone(index)
            self.assertEqual(
                index["linkCommand"][1], "-Wl,-Map=.pio/build/TEST/firmware.map"
            )
            plan = plan_fast_build(project, "TEST", index)
            self.assertEqual(plan["entries"], [])

            (project / "include/config.h").write_text("#define VALUE 2\n")
            plan = plan_fast_build(project, "TEST", index)
            self.assertEqual(
                sorted(entry["source"] for entry in plan["entries"]),
                ["lib/other.c", "src/main.c"],
            )

            (project / "notes.txt").write_text("changed notes\n")
            plan = plan_fast_build(project, "TEST", index)
            self.assertEqual(
                sorted(entry["source"] for entry in plan["entries"]),
                ["lib/other.c", "src/main.c"],
            )
            self.assertEqual(plan["unmatched"], ["notes.txt"])

            (project / "src/new.c").write_text("int new_function(void) { return 0; }\n")
            self.assertIsNone(plan_fast_build(project, "TEST", index))
            self.assertFalse(
                refresh_fast_build_cache(
                    project,
                    "TEST",
                    binding,
                    "store-1",
                    commands,
                )
            )

    def test_executes_changed_compile_and_relink(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            project, compile_commands, commands = self.make_project(root)
            self.make_scripts(root)
            binding = {"coreRequestKey": "r", "coreInputKey": "i"}
            self.assertTrue(
                create_fast_build_cache(
                    project,
                    "TEST",
                    binding,
                    "store-1",
                    compile_commands,
                    commands,
                )
            )
            index = load_fast_build_cache(project, "TEST", binding, "store-1")
            (project / "src/main.c").write_text("int main(void) { return 1; }\n")
            plan = plan_fast_build(project, "TEST", index)
            self.assertEqual(len(plan["entries"]), 1)
            evidence = execute_fast_build(project, "TEST", index, plan)
            self.assertEqual(evidence["compiled"], 1)
            self.assertEqual(evidence["compiledChanged"], 1)
            self.assertTrue(evidence["linked"])
            self.assertTrue((project / ".pio/build/TEST/firmware.elf").is_file())
            self.assertTrue((project / ".pio/build/TEST/firmware.bin").is_file())

    def test_rebuilds_framework_archive_when_member_changes(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            project, compile_commands, commands = self.make_project(root)
            self.make_scripts(root)

            framework_source = project / "src/FrameworkArduino.cpp"
            framework_source.write_text("int framework(void) { return 1; }\n")
            framework_output = (
                ".pio/build/TEST/FrameworkArduino/framework.c.o"
            )
            framework_dir = project / ".pio/build/TEST/FrameworkArduino"
            framework_dir.mkdir()
            (framework_dir / "framework.c.d").write_text(
                f"{framework_output}: src/FrameworkArduino.cpp\n"
            )

            compiler = root / "xtensa-esp32s3-elf-g++"
            compiler.write_text(
                "#!/bin/sh\n"
                "set -eu\n"
                "mkdir -p \"$(dirname \"$2\")\"\n"
                "printf 'compiled:%s\\n' \"$(cat \"$1\")\" > \"$2\"\n"
            )
            compiler.chmod(0o755)
            archive_tool = root / "xtensa-esp32s3-elf-gcc-ar"
            archive_tool.write_text(
                "#!/bin/sh\n"
                "set -eu\n"
                "printf '%s\\n' \"$@\" > \"$2\"\n"
            )
            archive_tool.chmod(0o755)

            compile_entries = json.loads(compile_commands.read_text())
            compile_entries.append(
                {
                    "directory": str(project),
                    "file": "src/FrameworkArduino.cpp",
                    "output": framework_output,
                    "command": (
                        f"{compiler} src/FrameworkArduino.cpp "
                        f"{framework_output}"
                    ),
                }
            )
            compile_commands.write_text(json.dumps(compile_entries))
            command_data = json.loads(commands.read_text())
            archive = project / ".pio/build/TEST/libFrameworkArduino.a"
            command_data["linkCommand"].insert(1, str(archive))
            commands.write_text(json.dumps(command_data))

            binding = {"coreRequestKey": "r", "coreInputKey": "i"}
            self.assertTrue(
                create_fast_build_cache(
                    project,
                    "TEST",
                    binding,
                    "store-1",
                    compile_commands,
                    commands,
                )
            )
            index = load_fast_build_cache(project, "TEST", binding, "store-1")
            self.assertEqual(
                index["archives"][0]["path"],
                ".pio/build/TEST/libFrameworkArduino.a",
            )
            self.assertEqual(index["archives"][0]["members"], [framework_output])

            archive.write_text("old archive\n")
            framework_source.write_text("int framework(void) { return 2; }\n")
            plan = plan_fast_build(project, "TEST", index)
            evidence = execute_fast_build(project, "TEST", index, plan)

            self.assertEqual(evidence["compiled"], 1)
            self.assertTrue(evidence["linked"])
            self.assertIn(framework_output, archive.read_text())

    def test_identity_headers_are_created(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            project = Path(directory)
            ensure_metadata_identity_files(
                project, "TEST", "a" * 40, "2026-01-01T00:00:00Z"
            )
            directory_path = (
                project
                / ".pio/open-bike-build/build-identity/TEST"
            )
            self.assertIn(
                f"#define GIT_SHA {json.dumps('a' * 40)}",
                (directory_path / "firmware_identity.h").read_text(),
            )
            self.assertIn(
                "#define __DATE__ \"Jan  1 1970\"",
                (directory_path / "firmware_compile_clock.h").read_text(),
            )


if __name__ == "__main__":
    unittest.main()
