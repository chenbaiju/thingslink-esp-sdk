#!/usr/bin/env python3
"""Compile and execute host unit tests, stack checks, and dual-platform ESP32/ESP8266 stub checks."""

from __future__ import annotations

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

CXX_FLAGS = [
    "-std=c++17",
    "-fno-exceptions",
    "-fno-rtti",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-Wpedantic",
    "-fsanitize=address,undefined",
]

STACK_CHECK_LIMIT_BYTES = 1024
STACK_CHECK_FLAGS = [
    "-std=c++17",
    "-Os",
    "-fno-exceptions",
    "-fno-rtti",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-Wpedantic",
    f"-Wframe-larger-than={STACK_CHECK_LIMIT_BYTES}",
]
ESP32_STUB_DEFINES = [
    "-DARDUINO=10812",
    "-DARDUINO_ARCH_ESP32",
]
ESP8266_STUB_DEFINES = [
    "-DARDUINO=10812",
    "-DARDUINO_ARCH_ESP8266",
    "-DESP8266",
]
EXAMPLE_STUB_FLAGS = [
    "-std=c++17",
    "-fno-exceptions",
    "-fno-rtti",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-Wpedantic",
    *ESP32_STUB_DEFINES,
    "-DTHINGSLINK_STUB_IDF_MAJOR=5",
]
ESP8266_EXAMPLE_STUB_FLAGS = [
    "-std=c++17",
    "-fno-exceptions",
    "-fno-rtti",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-Wpedantic",
    *ESP8266_STUB_DEFINES,
]

STACK_CHECK_SOURCES = [
    "ThingsLinkProtocol.cpp",
    "ThingsLinkTimeSync.cpp",
    "ThingsLinkTransport.cpp",
    "ThingsLinkStorage.cpp",
    "ThingsLinkCertClient.cpp",
    "ThingsLinkMQTT.cpp",
    "ThingsLinkWiFiManager.cpp",
    "ThingsLinkBLEProvisioning.cpp",
]

ALL_EXAMPLES = [
    "examples/01.Basic_Connect/mqtt_v2_credentials/mqtt_v2_credentials.ino",
    "examples/01.Basic_Connect/mqtt_auto_certificate/mqtt_auto_certificate.ino",
    "examples/01.Basic_Connect/mqtt_product_register/mqtt_product_register.ino",
    "examples/01.Basic_Connect/04_Connect_MqttWss/04_Connect_MqttWss.ino",
    "examples/02.WiFi_Provisioning/softap_web_and_api/softap_web_and_api.ino",
    "examples/02.WiFi_Provisioning/ble_prov_security1/ble_prov_security1.ino",
    "examples/03.MQTT_Communicate/property_report_and_set/property_report_and_set.ino",
    "examples/03.MQTT_Communicate/property_get/property_get.ino",
    "examples/03.MQTT_Communicate/event_report/event_report.ino",
    "examples/03.MQTT_Communicate/command_handle/command_handle.ino",
    "examples/03.MQTT_Communicate/custom_data_stream/custom_data_stream.ino",
    "examples/03.MQTT_Communicate/runtime_log_and_time/runtime_log_and_time.ino",
    "examples/04.IoT_Tutorials/relay_smart_switch/relay_smart_switch.ino",
    "examples/04.IoT_Tutorials/sensor_temp_humidity/sensor_temp_humidity.ino",
    "examples/04.IoT_Tutorials/http_ota_controlled/http_ota_controlled.ino",
    "examples/04.IoT_Tutorials/uart_dtu_passthrough/uart_dtu_passthrough.ino",
]

SUITES = [
    ("test_protocol", "test_protocol.cpp", ["ThingsLinkProtocol.cpp"]),
    ("test_time_sync", "test_time_sync.cpp", ["ThingsLinkProtocol.cpp", "ThingsLinkTimeSync.cpp"]),
    ("test_wifi_retry", "test_wifi_retry.cpp", []),
    (
        "test_mqtt_client",
        "test_mqtt_client.cpp",
        [
            "ThingsLinkProtocol.cpp",
            "ThingsLinkTimeSync.cpp",
            "ThingsLinkTransport.cpp",
            "ThingsLinkStorage.cpp",
            "ThingsLinkCertClient.cpp",
            "ThingsLinkMQTT.cpp",
        ],
    ),
    (
        "test_storage_and_cert",
        "test_storage_and_cert.cpp",
        [
            "ThingsLinkProtocol.cpp",
            "ThingsLinkTimeSync.cpp",
            "ThingsLinkTransport.cpp",
            "ThingsLinkStorage.cpp",
            "ThingsLinkCertClient.cpp",
            "ThingsLinkMQTT.cpp",
        ],
    ),
    (
        "test_wifi_manager",
        "test_wifi_manager.cpp",
        [
            "ThingsLinkProtocol.cpp",
            "ThingsLinkTimeSync.cpp",
            "ThingsLinkTransport.cpp",
            "ThingsLinkStorage.cpp",
            "ThingsLinkCertClient.cpp",
            "ThingsLinkMQTT.cpp",
            "ThingsLinkWiFiManager.cpp",
        ],
    ),
    (
        "test_stream_transport",
        "test_stream_transport.cpp",
        [
            "ThingsLinkProtocol.cpp",
            "ThingsLinkTimeSync.cpp",
            "ThingsLinkTransport.cpp",
            "ThingsLinkStorage.cpp",
            "ThingsLinkCertClient.cpp",
            "ThingsLinkMQTT.cpp",
            "ThingsLinkWiFiManager.cpp",
        ],
    ),
    (
        "test_ble_provisioning",
        "test_ble_provisioning.cpp",
        [
            "ThingsLinkProtocol.cpp",
            "ThingsLinkTimeSync.cpp",
            "ThingsLinkTransport.cpp",
            "ThingsLinkStorage.cpp",
            "ThingsLinkCertClient.cpp",
            "ThingsLinkMQTT.cpp",
            "ThingsLinkWiFiManager.cpp",
            "ThingsLinkBLEProvisioning.cpp",
        ],
    ),
]

SUMMARY_RE = re.compile(r"^\[SUITE\]\s+(\S+):\s+passed=(\d+)\s+failed=(\d+)\s*$")


def detect_compiler() -> str:
    env_cxx = os.environ.get("CXX")
    if env_cxx:
        resolved = shutil.which(env_cxx)
        if resolved:
            return resolved
    for candidate in ("clang++", "g++"):
        resolved = shutil.which(candidate)
        if resolved:
            return resolved
    raise RuntimeError("No C++17 compiler found (checked CXX, clang++, g++).")


def run_compile_check(cmd: list[str], fail_label: str) -> bool:
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        print(fail_label)
        if proc.stdout:
            print(proc.stdout, end="")
        if proc.stderr:
            print(proc.stderr, end="", file=sys.stderr)
        return False
    return True


def main() -> int:
    tests_dir = Path(__file__).resolve().parent
    sdk_dir = tests_dir.parent
    src_dir = sdk_dir / "src"
    stubs_dir = tests_dir / "esp32_stubs"
    esp8266_stubs_dir = tests_dir / "esp8266_stubs"

    compiler = detect_compiler()
    ver_proc = subprocess.run(
        [compiler, "--version"],
        check=True,
        capture_output=True,
        text=True,
    )
    compiler_version = ver_proc.stdout.splitlines()[0].strip() if ver_proc.stdout else compiler
    print(f"Compiler: {compiler} ({compiler_version})")
    print(f"Flags:    {' '.join(CXX_FLAGS)}")

    total_passed = 0
    total_failed = 0
    any_error = False

    with tempfile.TemporaryDirectory(prefix="thingslink-esp-sdk-tests-") as tmp_dir:
        build_dir = Path(tmp_dir)

        # 1. Pure host stack-frame gate (<= 1024 B under -Os).
        stack_ok = True
        for src_name in STACK_CHECK_SOURCES:
            obj_path = build_dir / (Path(src_name).stem + ".host.stack.o")
            stack_cmd = [
                compiler,
                *STACK_CHECK_FLAGS,
                f"-I{src_dir}",
                "-c",
                str(src_dir / src_name),
                "-o",
                str(obj_path),
            ]
            if not run_compile_check(stack_cmd, f"[HOST-UNIT] [STACK-CHECK] FAIL {src_name}"):
                stack_ok = False
                any_error = True
        if stack_ok:
            print(f"[HOST-UNIT] [STACK-CHECK] PASS (<= {STACK_CHECK_LIMIT_BYTES} bytes)")

        # 2. ESP32 dual-IDF stub compile + stack-frame gate (IDF 5.x and IDF 4.4).
        for idf_major, idf_label in ((5, "IDF 5.x"), (4, "IDF 4.4")):
            stub_ok = True
            for src_name in STACK_CHECK_SOURCES:
                obj_path = build_dir / f"{Path(src_name).stem}.esp32_idf{idf_major}.o"
                stub_cmd = [
                    compiler,
                    *STACK_CHECK_FLAGS,
                    *ESP32_STUB_DEFINES,
                    f"-DTHINGSLINK_STUB_IDF_MAJOR={idf_major}",
                    f"-I{stubs_dir}",
                    f"-I{src_dir}",
                    "-c",
                    str(src_dir / src_name),
                    "-o",
                    str(obj_path),
                ]
                if not run_compile_check(
                    stub_cmd,
                    f"[ESP32-STUB] [ESP32-STUB-CHECK] FAIL ({idf_label}) {src_name}",
                ):
                    stub_ok = False
                    any_error = True
            if stub_ok:
                print(
                    f"[ESP32-STUB] [ESP32-STUB-CHECK] {idf_label} PASS "
                    f"(<= {STACK_CHECK_LIMIT_BYTES} bytes)"
                )

        # 3. ESP32 stub compile check for all 15 Arduino .ino examples.
        examples_ok = True
        checked_examples = 0
        for rel_ino in ALL_EXAMPLES:
            ino_path = sdk_dir / rel_ino
            if not ino_path.is_file():
                print(f"[ESP32-STUB] [EXAMPLE-STUB-CHECK] MISSING {rel_ino}")
                examples_ok = False
                any_error = True
                continue
            obj_path = build_dir / f"example_{checked_examples}_{ino_path.stem}.o"
            example_cmd = [
                compiler,
                *EXAMPLE_STUB_FLAGS,
                f"-I{stubs_dir}",
                f"-I{src_dir}",
                "-x",
                "c++",
                "-c",
                str(ino_path),
                "-o",
                str(obj_path),
            ]
            if not run_compile_check(
                example_cmd,
                f"[ESP32-STUB] [EXAMPLE-STUB-CHECK] FAIL {rel_ino}",
            ):
                examples_ok = False
                any_error = True
            else:
                checked_examples += 1
        if examples_ok:
            print(
                f"[ESP32-STUB] [EXAMPLE-STUB-CHECK] PASS "
                f"({checked_examples}/{len(ALL_EXAMPLES)} examples)"
            )
        print(
            "[ESP32-STUB] NOTE: Stub compilation validates host syntax/types/stack only; "
            "it does NOT replace real arduino-cli target compilation."
        )

        # 3b. ESP8266 stub compile + stack-frame gate (<= 1024 B) & 15 example checks.
        esp8266_core_ok = True
        for src_name in STACK_CHECK_SOURCES:
            obj_path = build_dir / f"{Path(src_name).stem}.esp8266.o"
            stub_cmd = [
                compiler,
                *STACK_CHECK_FLAGS,
                *ESP8266_STUB_DEFINES,
                f"-I{esp8266_stubs_dir}",
                f"-I{src_dir}",
                "-c",
                str(src_dir / src_name),
                "-o",
                str(obj_path),
            ]
            if not run_compile_check(
                stub_cmd,
                f"[ESP8266-STUB] [ESP8266-STUB-CHECK] FAIL {src_name}",
            ):
                esp8266_core_ok = False
                any_error = True
        if esp8266_core_ok:
            print(
                f"[ESP8266-STUB] [ESP8266-STUB-CHECK] PASS "
                f"(<= {STACK_CHECK_LIMIT_BYTES} bytes)"
            )

        esp8266_ex_ok = True
        esp8266_checked = 0
        for rel_ino in ALL_EXAMPLES:
            ino_path = sdk_dir / rel_ino
            if not ino_path.is_file():
                print(f"[ESP8266-STUB] [EXAMPLE-STUB-CHECK] MISSING {rel_ino}")
                esp8266_ex_ok = False
                any_error = True
                continue
            obj_path = build_dir / f"esp8266_example_{esp8266_checked}_{ino_path.stem}.o"
            example_cmd = [
                compiler,
                *ESP8266_EXAMPLE_STUB_FLAGS,
                f"-I{esp8266_stubs_dir}",
                f"-I{src_dir}",
                "-x",
                "c++",
                "-c",
                str(ino_path),
                "-o",
                str(obj_path),
            ]
            if not run_compile_check(
                example_cmd,
                f"[ESP8266-STUB] [EXAMPLE-STUB-CHECK] FAIL {rel_ino}",
            ):
                esp8266_ex_ok = False
                any_error = True
            else:
                esp8266_checked += 1
        if esp8266_ex_ok:
            print(
                f"[ESP8266-STUB] [EXAMPLE-STUB-CHECK] PASS "
                f"({esp8266_checked}/{len(ALL_EXAMPLES)} examples)"
            )
        print(
            "[ESP8266-STUB] NOTE: ESP8266 stub compilation validates host syntax/types/stack/DRAM "
            "only; it does NOT replace real arduino-cli target compilation."
        )

        # 4. Pure host ASan/UBSan unit & negative test suites.
        print("[HOST-UNIT] Running ASan/UBSan test suites...")
        for suite_name, test_file, core_sources in SUITES:
            binary = build_dir / suite_name
            sources = [str(tests_dir / test_file)] + [str(src_dir / s) for s in core_sources]
            compile_cmd = [
                compiler,
                *CXX_FLAGS,
                f"-I{src_dir}",
                *sources,
                "-o",
                str(binary),
            ]
            if not run_compile_check(compile_cmd, f"[HOST-UNIT] [BUILD FAIL] {suite_name}"):
                any_error = True
                continue

            run = subprocess.run([str(binary)], capture_output=True, text=True)
            if run.stdout:
                print(run.stdout, end="")
            if run.stderr:
                print(run.stderr, end="", file=sys.stderr)

            matched = False
            for line in run.stdout.splitlines():
                m = SUMMARY_RE.match(line.strip())
                if m:
                    matched = True
                    passed = int(m.group(2))
                    failed = int(m.group(3))
                    total_passed += passed
                    total_failed += failed
                    if failed != 0:
                        any_error = True
            if run.returncode != 0 or not matched:
                print(f"[HOST-UNIT] [RUN FAIL] {suite_name} (exit={run.returncode})")
                any_error = True

        # 5. ESP32 stub-linked transport tests (IDF 5.x and IDF 4.4) under ASan/UBSan.
        print("[ESP32-STUB] Running Esp32MqttTransport WSS/TLS stub suites...")
        for idf_major in (5, 4):
            suite_name = f"test_esp32_transport_wss_idf{idf_major}"
            binary = build_dir / suite_name
            compile_cmd = [
                compiler,
                *CXX_FLAGS,
                *ESP32_STUB_DEFINES,
                f"-DTHINGSLINK_STUB_IDF_MAJOR={idf_major}",
                f"-I{stubs_dir}",
                f"-I{src_dir}",
                str(tests_dir / "test_esp32_transport_wss.cpp"),
                str(src_dir / "ThingsLinkTransport.cpp"),
                "-o",
                str(binary),
            ]
            if not run_compile_check(compile_cmd, f"[ESP32-STUB] [BUILD FAIL] {suite_name}"):
                any_error = True
                continue

            run = subprocess.run([str(binary)], capture_output=True, text=True)
            if run.stdout:
                print(run.stdout, end="")
            if run.stderr:
                print(run.stderr, end="", file=sys.stderr)

            matched = False
            for line in run.stdout.splitlines():
                m = SUMMARY_RE.match(line.strip())
                if m:
                    matched = True
                    passed = int(m.group(2))
                    failed = int(m.group(3))
                    total_passed += passed
                    total_failed += failed
                    if failed != 0:
                        any_error = True
            if run.returncode != 0 or not matched:
                print(f"[ESP32-STUB] [RUN FAIL] {suite_name} (exit={run.returncode})")
                any_error = True

    print(f"[HOST-UNIT] [TOTAL] passed={total_passed} failed={total_failed}")
    return 1 if (any_error or total_failed > 0 or total_passed == 0) else 0


if __name__ == "__main__":
    sys.exit(main())
