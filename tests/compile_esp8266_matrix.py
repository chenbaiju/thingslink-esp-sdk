#!/usr/bin/env python3
"""ESP8266/ESP8285 arduino-cli compilation matrix for thingslink-esp-sdk.

Targets esp8266:esp8266:nodemcuv2 and esp8266:esp8266:esp8285 across all 15 Arduino examples
(including graceful compile-time fallback of BLE provisioning example).
If arduino-cli or the esp8266:esp8266 core is unavailable, reports NOTRUN cleanly
with exit code 2 and never fabricates a PASS result.
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

NOTRUN_EXIT_CODE = 2

ESP8266_BOARDS = [
    "esp8266:esp8266:nodemcuv2",
    "esp8266:esp8266:esp8285",
]

EXAMPLES = [
    "examples/01.Basic_Connect/mqtt_v2_credentials",
    "examples/01.Basic_Connect/mqtt_auto_certificate",
    "examples/01.Basic_Connect/mqtt_product_register",
    "examples/01.Basic_Connect/04_Connect_MqttWss",
    "examples/02.WiFi_Provisioning/softap_web_and_api",
    "examples/02.WiFi_Provisioning/ble_prov_security1",
    "examples/03.MQTT_Communicate/property_report_and_set",
    "examples/03.MQTT_Communicate/property_get",
    "examples/03.MQTT_Communicate/event_report",
    "examples/03.MQTT_Communicate/command_handle",
    "examples/03.MQTT_Communicate/custom_data_stream",
    "examples/03.MQTT_Communicate/runtime_log_and_time",
    "examples/04.IoT_Tutorials/relay_smart_switch",
    "examples/04.IoT_Tutorials/sensor_temp_humidity",
    "examples/04.IoT_Tutorials/http_ota_controlled",
    "examples/04.IoT_Tutorials/uart_dtu_passthrough",
]

SKETCH_RE = re.compile(r"Sketch uses\s+(\d+)\s+bytes\s+\((\d+)%\)")
RAM_RE = re.compile(r"Global variables use\s+(\d+)\s+bytes\s+\((\d+)%\)")
ESP8266_FLASH_RE = re.compile(
    r"Code in flash[^\n]*used\s+(\d+)\s*/\s*(\d+)\s+bytes\s+\((\d+)%\)"
)
ESP8266_RAM_RE = re.compile(
    r"Variables and constants in RAM[^\n]*used\s+(\d+)\s*/\s*(\d+)\s+bytes\s+\((\d+)%\)"
)

INSTALL_HINT = (
    "brew install arduino-cli && "
    "arduino-cli core update-index --additional-urls "
    "https://arduino.esp8266.com/stable/package_esp8266com_index.json && "
    "arduino-cli core install esp8266:esp8266 --additional-urls "
    "https://arduino.esp8266.com/stable/package_esp8266com_index.json"
)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Run ESP8266/ESP8285 arduino-cli compilation matrix across all boards and examples."
    )
    parser.add_argument(
        "--board",
        action="append",
        default=[],
        help="Filter target board FQBN or substring (repeatable, e.g. --board nodemcuv2).",
    )
    parser.add_argument(
        "--example",
        action="append",
        default=[],
        help="Filter example name or relative path substring (repeatable).",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Print planned board x example matrix and detected toolchain without compiling.",
    )
    return parser.parse_args()


def filter_items(items: list[str], filters: list[str]) -> list[str]:
    if not filters:
        return list(items)
    lowered = [f.lower() for f in filters]
    return [item for item in items if any(flt in item.lower() for flt in lowered)]


def detect_esp8266_core(arduino_cli: str) -> str | None:
    proc = subprocess.run(
        [arduino_cli, "core", "list", "--format", "json"],
        capture_output=True,
        text=True,
    )
    if proc.returncode == 0 and proc.stdout.strip():
        try:
            parsed = json.loads(proc.stdout)
            platforms = parsed.get("platforms", []) if isinstance(parsed, dict) else parsed
            if isinstance(platforms, list):
                for entry in platforms:
                    if not isinstance(entry, dict):
                        continue
                    pid = str(entry.get("id") or entry.get("ID") or "")
                    if pid == "esp8266:esp8266":
                        return str(entry.get("installed") or entry.get("installed_version") or "unknown")
        except json.JSONDecodeError:
            pass

    fallback = subprocess.run(
        [arduino_cli, "core", "list"],
        capture_output=True,
        text=True,
    )
    if fallback.returncode == 0:
        for line in fallback.stdout.splitlines():
            parts = line.split()
            if parts and parts[0] == "esp8266:esp8266":
                return parts[1] if len(parts) > 1 else "installed"
    return None


def get_arduino_cli_version(arduino_cli: str) -> str:
    proc = subprocess.run(
        [arduino_cli, "version"],
        capture_output=True,
        text=True,
    )
    if proc.returncode == 0 and proc.stdout.strip():
        return proc.stdout.splitlines()[0].strip()
    return arduino_cli


def supports_build_cache_flag(arduino_cli: str) -> bool:
    proc = subprocess.run(
        [arduino_cli, "compile", "--help"],
        capture_output=True,
        text=True,
    )
    return proc.returncode == 0 and "--build-cache-path" in (proc.stdout or "")


def find_sketch_bin_size(build_dir: Path, sketch_name: str) -> int | None:
    candidates = [
        build_dir / f"{sketch_name}.ino.bin",
        build_dir / f"{sketch_name}.bin",
    ]
    for path in candidates:
        if path.is_file():
            return path.stat().st_size
    return None


def main() -> int:
    args = parse_args()
    sdk_dir = Path(__file__).resolve().parent.parent

    boards = filter_items(ESP8266_BOARDS, args.board)
    examples = filter_items(EXAMPLES, args.example)
    if not boards:
        print("[ESP8266-MATRIX] ERROR: No boards matched --board filter.", file=sys.stderr)
        return 1
    if not examples:
        print("[ESP8266-MATRIX] ERROR: No examples matched --example filter.", file=sys.stderr)
        return 1

    arduino_cli = shutil.which("arduino-cli")
    esp8266_core_ver = detect_esp8266_core(arduino_cli) if arduino_cli else None

    if args.dry_run:
        print("[ESP8266-MATRIX] DRY-RUN")
        print(f"SDK directory:    {sdk_dir}")
        print(f"arduino-cli:      {arduino_cli if arduino_cli else 'NOT FOUND'}")
        print(f"esp8266:esp8266:  {esp8266_core_ver if esp8266_core_ver else 'NOT INSTALLED'}")
        print(
            f"Planned matrix:   {len(boards)} board(s) x {len(examples)} example(s) = "
            f"{len(boards) * len(examples)} build(s)"
        )
        for board in boards:
            for ex in examples:
                print(f"  - {board} :: {ex}")
        return 0

    if not arduino_cli:
        print("[ESP8266-MATRIX] NOTRUN: 'arduino-cli' was not found in PATH.")
        print(f"[ESP8266-MATRIX] Install toolchain with:\n  {INSTALL_HINT}")
        return NOTRUN_EXIT_CODE

    if not esp8266_core_ver:
        print(
            f"[ESP8266-MATRIX] NOTRUN: 'esp8266:esp8266' core is not installed "
            f"(cli: {get_arduino_cli_version(arduino_cli)})."
        )
        print(
            "[ESP8266-MATRIX] Install ESP8266 core with:\n"
            "  arduino-cli core update-index --additional-urls "
            "https://arduino.esp8266.com/stable/package_esp8266com_index.json && "
            "arduino-cli core install esp8266:esp8266 --additional-urls "
            "https://arduino.esp8266.com/stable/package_esp8266com_index.json"
        )
        return NOTRUN_EXIT_CODE

    cli_ver = get_arduino_cli_version(arduino_cli)
    use_cache_flag = supports_build_cache_flag(arduino_cli)
    max_workers = min(len(boards), max(1, (os.cpu_count() or 2) // 2), 4)
    per_compile_jobs = max(1, (os.cpu_count() or 2) // max_workers)
    print(f"[ESP8266-MATRIX] Toolchain: {cli_ver} | core esp8266:esp8266={esp8266_core_ver}")
    print(
        f"[ESP8266-MATRIX] Running {len(boards)} board(s) x {len(examples)} example(s) "
        f"(parallel_boards={max_workers}, jobs_per_board={per_compile_jobs})...",
        flush=True,
    )

    def compile_board(board: str) -> tuple[list[tuple[str, str, str, str, str]], int, int, list[str]]:
        board_rows: list[tuple[str, str, str, str, str]] = []
        board_passed = 0
        board_failed = 0
        err_logs: list[str] = []

        with tempfile.TemporaryDirectory(prefix="thingslink-esp8266-cache-") as tmp_cache:
            build_env = os.environ.copy()
            build_env["ARDUINO_BUILD_CACHE_PATH"] = tmp_cache
            build_env["ARDUINO_BUILD_CACHE_COMPILATIONS_BEFORE_PURGE"] = "0"

            for rel_ex in examples:
                sketch_dir = sdk_dir / rel_ex
                sketch_name = sketch_dir.name
                if not (sketch_dir / f"{sketch_name}.ino").is_file():
                    board_failed += 1
                    board_rows.append((board, rel_ex, "MISSING", "-", "-"))
                    continue

                with tempfile.TemporaryDirectory(prefix="thingslink-esp8266-build-") as tmp_build:
                    build_path = Path(tmp_build)
                    cmd = [
                        arduino_cli,
                        "compile",
                        "--fqbn",
                        board,
                        "--library",
                        str(sdk_dir),
                        "--build-path",
                        str(build_path),
                        "--jobs",
                        str(per_compile_jobs),
                    ]
                    if use_cache_flag:
                        cmd.extend(["--build-cache-path", tmp_cache])
                    cmd.extend(
                        [
                            "--warnings",
                            "all",
                            str(sketch_dir),
                        ]
                    )
                    proc = subprocess.run(cmd, capture_output=True, text=True, env=build_env)
                    combined = (proc.stdout or "") + "\n" + (proc.stderr or "")
                    if proc.returncode != 0:
                        board_failed += 1
                        board_rows.append((board, rel_ex, "FAIL", "-", "-"))
                        msg = f"[ESP8266-MATRIX] FAIL {board} :: {rel_ex}\n"
                        if proc.stdout:
                            msg += proc.stdout
                        if proc.stderr:
                            msg += proc.stderr
                        err_logs.append(msg)
                        continue

                    board_passed += 1
                    for line in (proc.stderr or "").splitlines():
                        if "thingslink-esp-sdk" in line and "warning:" in line:
                            err_logs.append(f"[ESP8266-MATRIX] WARN {board} :: {rel_ex}: {line}\n")
                    sketch_match = SKETCH_RE.search(combined)
                    esp8266_flash_match = ESP8266_FLASH_RE.search(combined)
                    ram_match = RAM_RE.search(combined)
                    esp8266_ram_match = ESP8266_RAM_RE.search(combined)
                    if sketch_match:
                        flash_str = f"{sketch_match.group(1)} B ({sketch_match.group(2)}%)"
                    elif esp8266_flash_match:
                        flash_str = (
                            f"{esp8266_flash_match.group(1)} B ({esp8266_flash_match.group(3)}%)"
                        )
                    else:
                        bin_size = find_sketch_bin_size(build_path, sketch_name)
                        flash_str = f"{bin_size} B" if bin_size is not None else "n/a"
                    if ram_match:
                        ram_str = f"{ram_match.group(1)} B ({ram_match.group(2)}%)"
                    elif esp8266_ram_match:
                        ram_str = f"{esp8266_ram_match.group(1)} B ({esp8266_ram_match.group(3)}%)"
                    else:
                        ram_str = "n/a"
                    board_rows.append((board, rel_ex, "PASS", flash_str, ram_str))

        return board_rows, board_passed, board_failed, err_logs

    rows: list[tuple[str, str, str, str, str]] = []
    passed = 0
    failed = 0

    with ThreadPoolExecutor(max_workers=max_workers) as executor:
        for board_rows, b_pass, b_fail, b_errs in executor.map(compile_board, boards):
            rows.extend(board_rows)
            passed += b_pass
            failed += b_fail
            for err_msg in b_errs:
                print(err_msg, end="", file=sys.stderr)

    print("\n| Board FQBN | Example | Status | Flash / Sketch | RAM (Globals) |")
    print("| --- | --- | --- | ---: | ---: |")
    for board, rel_ex, status, flash_str, ram_str in rows:
        print(f"| `{board}` | `{rel_ex}` | {status} | {flash_str} | {ram_str} |")

    print(f"\n[ESP8266-MATRIX] SUMMARY: passed={passed} failed={failed}")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
