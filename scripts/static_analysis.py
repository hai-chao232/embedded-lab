#!/usr/bin/env python3
"""Run the pinned Cppcheck pass over this repository's own C sources.

The CI workflow installs the exact cppcheck Python package from
requirements-static-analysis.txt and calls this script.  Local users can do the same:

    python -m pip install -r requirements-static-analysis.txt
    python scripts/static_analysis.py

Only common/, platform/stm32f446ze/ and experiments/ are analysed.  Findings
inside third_party/STM32CubeF4 are vendor-CMSIS noise and are suppressed; CMSIS
headers still need to be readable so cppcheck can resolve the register types.
The toolchain macros below only tell CMSIS which compiler-adaptation header to
inspect; Cppcheck itself is not compiling the firmware.
"""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]

INCLUDE_DIRS = (
    ROOT / "common",
    ROOT / "platform" / "stm32f446ze",
    ROOT / "platform" / "stm32f446ze" / "clock",
    ROOT / "platform" / "stm32f446ze" / "console",
    ROOT / "third_party" / "STM32CubeF4" / "Drivers" / "CMSIS" / "Include",
    ROOT
    / "third_party"
    / "STM32CubeF4"
    / "Drivers"
    / "CMSIS"
    / "Device"
    / "ST"
    / "STM32F4xx"
    / "Include",
)

SOURCE_DIRS = (
    ROOT / "common",
    ROOT / "platform" / "stm32f446ze",
    ROOT / "experiments",
)


def main() -> int:
    missing = [str(path) for path in INCLUDE_DIRS if not path.is_dir()]
    if missing:
        print(
            "static_analysis.py: missing include directories "
            "(did you run `git submodule update --init --recursive`?):",
            file=sys.stderr,
        )
        for path in missing:
            print(f"  {path}", file=sys.stderr)
        return 2

    command = [
        sys.executable,
        "-m",
        "cppcheck",
        "--quiet",
        "--enable=warning,performance,portability",
        "--std=c11",
        "--language=c",
        # Target is Cortex-M4 (32-bit pointers/unsigned long).  This is the
        # closest built-in Cppcheck model without a custom platform XML.
        "--platform=unix32",
        "--inline-suppr",
        # Newlib/libc headers are not present in the cross toolchain's sysroot
        # for Cppcheck; missing includes and vendor CMSIS findings are not ours.
        "--suppress=missingIncludeSystem",
        "--suppress=*:*third_party*",
        # Cppcheck 2.17 emits an informational branch limit as a diagnostic;
        # it is not a finding and would make every run noisy.
        "--suppress=normalCheckLevelMaxBranches",
        "--error-exitcode=1",
        "-DSTM32F446xx",
        "-DHSE_VALUE=8000000U",
        # Select the GNU branch in CMSIS cmsis_compiler.h.  The same values are
        # used by the GCC 15.3.1 toolchain pinned in BUILD.md/CI.
        "-D__GNUC__=15",
        "-D__GNUC_MINOR__=3",
        "-D__GNUC_PATCHLEVEL__=1",
    ]

    for directory in INCLUDE_DIRS:
        command.extend(("-I", str(directory)))
    command.extend(str(directory) for directory in SOURCE_DIRS)

    return subprocess.call(command)


if __name__ == "__main__":
    raise SystemExit(main())
