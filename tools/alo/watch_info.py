#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Raj Sharma
# SPDX-License-Identifier: Apache-2.0

"""Say which alo os file fits a watch, without changing anything on it.

It asks the watch for its version through the phone, over the Developer
Connection of the Pebble app: the same question the app asks each time it
connects. It prints the board, the slot the watch runs from, and the command
that installs the right half of a bundle.

    python tools/alo/watch_info.py --phone 192.168.1.20
"""

import argparse
import queue
import struct
import sys

WATCH_VERSION = 0x0010
RESPONSE = 0x01
# timestamp, tag, commit, flags, hardware platform, metadata version
FIRMWARE = struct.Struct(">I32s8sBBB")

FLAG_RECOVERY = 1 << 0
FLAG_DUAL_SLOT = 1 << 2
FLAG_SLOT_0 = 1 << 3

# FirmwareMetadataPlatform in pebble/system/firmware_metadata.h
BOARDS = {
    17: ("obelix_dvt", "Pebble Time 2"),
    18: ("obelix_pvt", "Pebble Time 2"),
    20: ("getafix_dvt", "Pebble Round 2"),
    21: ("getafix_dvt2", "Pebble Round 2"),
    22: ("obelix_pvt2", "Pebble Time 2"),
}


class Firmware:
    def __init__(self, data):
        _, tag, commit, flags, self.platform, _ = FIRMWARE.unpack(data)
        self.tag = tag.split(b"\0")[0].decode(errors="replace")
        self.commit = commit.split(b"\0")[0].decode(errors="replace")
        self.is_recovery = bool(flags & FLAG_RECOVERY)
        self.is_dual_slot = bool(flags & FLAG_DUAL_SLOT)
        self.slot = (
            (0 if flags & FLAG_SLOT_0 else 1)
            if self.is_dual_slot and not self.is_recovery
            else None
        )


def parse(payload):
    """The running and the recovery firmware of a version response."""
    size = FIRMWARE.size
    if len(payload) < 1 + 2 * size or payload[0] != RESPONSE:
        raise ValueError("not a version response")
    return Firmware(payload[1 : 1 + size]), Firmware(payload[1 + size : 1 + 2 * size])


def describe(running, recovery, bundle="normal_{board}_VERSION.pbz"):
    """Lines for a person, and whether alo os has a file for the watch."""
    board, name = BOARDS.get(running.platform, (None, None))
    lines = [
        f"Watch:     {name or 'not one alo os supports'}",
        f"Board:     {board or f'platform {running.platform}'}",
        f"Firmware:  {running.tag}",
        f"Recovery:  {recovery.tag or 'none found'}",
    ]
    if running.is_recovery:
        lines += ["Slot:      in recovery", ""]
        lines.append(
            "Leave recovery first: install stock PebbleOS from the Pebble app."
        )
        return lines, False
    lines.append(
        "Slot:      " + ("one only" if running.slot is None else str(running.slot))
    )
    if board is None or running.slot is None:
        lines += ["", "Do not install alo os on this watch."]
        return lines, False
    if recovery.platform != running.platform:
        lines += [
            "",
            f"The recovery firmware is for another board (platform {recovery.platform}).",
            "Do not install anything before finding out why.",
        ]
        return lines, False
    name = bundle.format(board=board)
    lines += [
        "",
        f"Your file: {name}",
        "In the Pebble app, sideload that file: it picks the slot itself.",
        "With the pebble tool, name the slot the watch does NOT run from:",
        f"  pebble fw install {name} --slot {1 - running.slot} --phone PHONE_IP",
    ]
    return lines, True


def ask(phone, timeout=15):
    from libpebble2.communication import PebbleConnection
    from libpebble2.communication.transports.websocket import WebsocketTransport

    answers = queue.Queue()

    def on_message(message):
        _, endpoint = struct.unpack_from(">HH", message)
        if endpoint == WATCH_VERSION and message[4:5] == bytes([RESPONSE]):
            answers.put(message[4:])

    pebble = PebbleConnection(WebsocketTransport(f"ws://{phone}:9000/"))
    pebble.connect()
    pebble.register_raw_inbound_handler(on_message)
    pebble.run_async()
    pebble.send_raw(struct.pack(">HHB", 1, WATCH_VERSION, 0))
    return answers.get(timeout=timeout)


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument(
        "--phone",
        required=True,
        help="IP address the Pebble app shows for the Developer Connection",
    )
    args = parser.parse_args()
    try:
        payload = ask(args.phone)
    except queue.Empty:
        sys.exit("The watch did not answer. Is it connected to the Pebble app?")
    except OSError as error:
        sys.exit(f"Cannot reach the Pebble app at {args.phone}: {error}")
    lines, fits = describe(*parse(payload))
    print("\n".join(lines))
    sys.exit(0 if fits else 1)


if __name__ == "__main__":
    main()
