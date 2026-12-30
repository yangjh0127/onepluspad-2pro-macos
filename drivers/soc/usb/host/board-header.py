#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate the board facts of the USB host driver: the port's switch and the reset trace."""
import argparse
from pathlib import Path
import tomllib


def trace_ppid(board):
    trace = board["usb"]["host"].get("trace_sdam_offset", 0)
    if not trace:
        return 0
    stage0 = board["boot"].get("stage0", {})
    if "sdam_ppid" not in stage0:
        raise SystemExit("trace_sdam_offset requires boot.stage0.sdam_ppid")
    taken = {
        "boot mailbox": (stage0.get("sdam_offset"), 8),
        "boot stage": (stage0.get("sdam_stage_offset"), 2),
        "sleep forensics": (board.get("sleep", {}).get("sdam_poll_offset"), 8),   # the reset cause shares its byte +6
        "RTC offset": (board.get("rtc", {}).get("sdam_offset"), 4),
        "restart reason": (board["boot"]["menu"]["reboot_reason_offset"], 1),
        "SoCCP start": (board.get("adsp", {}).get("soccp_sdam_offset"), 1),
    }
    if not 0x45 <= trace <= 0x7f - 2:
        raise SystemExit(f"trace_sdam_offset {trace:#x}: 3 bytes inside SDAM2 0x45..0x7f")
    for name, (first, count) in taken.items():
        if first is not None and first < trace + 3 and trace < first + count:
            raise SystemExit(f"trace_sdam_offset {trace:#x}..{trace + 2:#x} overlaps the {name} at {first:#x}")
    return stage0["sdam_ppid"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("board", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    board = tomllib.loads(args.board.read_text())
    host = board["usb"]["host"]
    trace = host.get("trace_sdam_offset", 0)
    force_gen1 = host.get("force_gen1", False)
    if not isinstance(force_gen1, bool):
        raise SystemExit(f"force_gen1 must be a boolean, got {force_gen1!r}")
    args.output.write_text("\n".join([
        "// SPDX-License-Identifier: BSD-2-Clause-Patent",
        "#pragma once",
        "#include <stdint.h>",
        "namespace erhaiusb {",
        "constexpr unsigned usbssPins[2] = {%d, %d};" % tuple(host["sbu_i2c_pins"]),
        f"constexpr uint8_t usbssAddress = {host['sbu_i2c_address']:#x};",
        f"constexpr int orientationGpio = {host.get('orientation_gpio', -1)};   // high for the reverse; -1: none",
        f"constexpr uint16_t traceSdamPpid = {trace_ppid(board):#x};",
        f"constexpr uint8_t traceSdamOffset = {trace:#x};",
        f"constexpr bool forceGen1 = {'true' if force_gen1 else 'false'};",
        "}", "",
    ]))


if __name__ == "__main__":
    main()
