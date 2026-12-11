#!/usr/bin/env python3
"""Unified arduino-cli compilation matrix runner for ESP32 + ESP8266/ESP8285.

Aggregates exit codes strictly across requested target platforms:
  - 1: any child platform failed to compile or received invalid filters
  - 2: no platform failed, but at least one requested platform reported NOTRUN
  - 0: all requested platforms completed cleanly (PASS in real mode, or DRY-RUN)
"""

from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
import sys

NOTRUN_EXIT_CODE = 2

PLATFORM_CONFIGS: dict[str, tuple[str, list[str]]] = {
    "esp32": (
        "compile_esp32_matrix.py",
        [
            "esp32:esp32:esp32",
            "esp32:esp32:esp32s2",
            "esp32:esp32:esp32s3",
            "esp32:esp32:esp32c3",
            "esp32:esp32:esp32c6",
        ],
    ),
    "esp8266": (
        "compile_esp8266_matrix.py",
        [
            "esp8266:esp8266:nodemcuv2",
            "esp8266:esp8266:esp8285",
        ],
    ),
}


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Run unified arduino-cli compilation matrices across ESP32 and ESP8266/ESP8285."
    )
    parser.add_argument(
        "--platform",
        choices=("esp32", "esp8266", "all"),
        default="all",
        help="Target platform matrix to invoke (default: all).",
    )
    parser.add_argument(
        "--board",
        action="append",
        default=[],
        help="Filter target board FQBN or substring (repeatable, e.g. --board esp32s3 --board nodemcuv2).",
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
        help="Print planned board x example matrices and detected toolchains without compiling.",
    )
    return parser.parse_args()


def matching_board_filters(boards: list[str], filters: list[str]) -> list[str]:
    if not filters:
        return []
    matched: list[str] = []
    for flt in filters:
        low = flt.lower()
        if any(low in b.lower() for b in boards):
            matched.append(flt)
    return matched


def main() -> int:
    args = parse_args()
    tests_dir = Path(__file__).resolve().parent

    selected_platforms = ["esp32", "esp8266"] if args.platform == "all" else [args.platform]

    run_plan: list[tuple[str, Path, list[str]]] = []
    for plat in selected_platforms:
        script_name, known_boards = PLATFORM_CONFIGS[plat]
        script_path = tests_dir / script_name
        if not script_path.is_file():
            print(f"[COMPILE-MATRIX] ERROR: Missing matrix script: {script_path}", file=sys.stderr)
            return 1

        plat_board_filters: list[str] = []
        if args.board:
            if args.platform == "all":
                plat_board_filters = matching_board_filters(known_boards, args.board)
                if not plat_board_filters:
                    continue
            else:
                plat_board_filters = list(args.board)

        child_args: list[str] = []
        for flt in plat_board_filters:
            child_args.extend(["--board", flt])
        for ex in args.example:
            child_args.extend(["--example", ex])
        if args.dry_run:
            child_args.append("--dry-run")

        run_plan.append((plat, script_path, child_args))

    if not run_plan:
        print(
            "[COMPILE-MATRIX] ERROR: No platform boards matched --board filter.",
            file=sys.stderr,
        )
        return 1

    results: list[tuple[str, int, str]] = []
    any_fail = False
    any_notrun = False

    for plat, script_path, child_args in run_plan:
        print(f"=== [COMPILE-MATRIX] Platform: {plat} ===")
        cmd = [sys.executable, str(script_path), *child_args]
        proc = subprocess.run(cmd)
        rc = proc.returncode
        if rc == 0:
            label = "DRY-RUN" if args.dry_run else "PASS"
        elif rc == NOTRUN_EXIT_CODE:
            label = "NOTRUN"
            any_notrun = True
        else:
            label = f"FAIL(exit={rc})"
            any_fail = True
        results.append((plat, rc, label))

    summary_parts = [f"{plat}={label}" for plat, _, label in results]
    print("=== [COMPILE-MATRIX] Summary ===")
    print(f"[COMPILE-MATRIX] Platforms: {', '.join(summary_parts)}")

    if any_fail:
        print("[COMPILE-MATRIX] RESULT: FAIL (one or more platforms failed)")
        return 1
    if any_notrun:
        print(
            "[COMPILE-MATRIX] RESULT: NOTRUN (missing arduino-cli or target core; "
            "real target compilation did not run)"
        )
        return NOTRUN_EXIT_CODE
    if args.dry_run:
        print("[COMPILE-MATRIX] RESULT: DRY-RUN OK (no target compilation executed)")
        return 0
    print("[COMPILE-MATRIX] RESULT: PASS (all requested target compilations succeeded)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
