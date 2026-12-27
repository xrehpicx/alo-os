# SPDX-FileCopyrightText: 2026 Raj Sharma
# SPDX-License-Identifier: Apache-2.0

"""The version an alo os build carries, as the Pebble app and the bootloader
read it, and what tools/alo/watch_info.py makes of a watch."""

import os
import re
import struct
import sys

import pytest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.join(ROOT, p) for p in ("tools", "tools/alo", "pebble/tools")]

import gitinfo
import pblboot
import watch_info

# From the Pebble app: SystemService.kt, FirmwareBootOrder.kt and
# FirmwareUpdateUiTracker.kt.
APP_VERSION = re.compile(r"v?([0-9]+)\.([0-9]+)(?:\.([0-9]+))?(?:-(.*))?")
APP_RELEASE = re.compile(r"^v?\d+(?:\.\d+)?(?:\.\d+)?(?:-(?:beta|rc)\d+)?$")


def test_tag_is_one_the_app_reads_and_leaves_alone():
    tag = gitinfo.get_git_revision()["TAG"]
    assert len(tag) <= 31
    match = APP_VERSION.search(tag)
    assert int(match[1]) >= 4
    assert match[4].startswith("alo-os-")
    # Not a release: the app never replaces it by itself. Dirty: nor nags.
    assert not APP_RELEASE.match(tag)
    assert tag.endswith("-dirty")


@pytest.mark.parametrize(
    "described,base",
    [("v4.48.0-1402-g70b6c051b", "v4.48.0"), ("v4.49.1", "v4.49.1")],
)
def test_tag_drops_what_git_adds(described, base):
    assert gitinfo.alo_os_tag(described).startswith(base + "-alo-os-")


def test_boot_priority(monkeypatch):
    """Above any release, by build time among its own, the same for both
    slots of one release."""
    tag = gitinfo.get_git_revision()["TAG"]
    release = pblboot.boot_priority("v255.255.255", 0xFFFFFFFF)
    monkeypatch.setenv("SOURCE_DATE_EPOCH", "1700000000")
    first = pblboot.boot_priority(tag, 0)
    assert first == pblboot.boot_priority(tag, 0)
    assert first > release
    monkeypatch.setenv("SOURCE_DATE_EPOCH", "1700000001")
    assert pblboot.boot_priority(tag, 0) > first


def firmware(platform, flags, tag=b"v4.48.4"):
    return struct.pack(">I32s8sBBB", 1, tag, b"abcdef0", flags, platform, 1)


def response(running, recovery):
    return b"\x01" + running + recovery + bytes(80)


def test_watch_info_round_2():
    found = watch_info.parse(response(firmware(21, 0b1100), firmware(21, 0b0101)))
    assert (found[0].slot, found[1].is_recovery) == (0, True)
    lines, fits = watch_info.describe(*found)
    text = "\n".join(lines)
    assert fits
    assert "getafix_dvt2" in text
    assert "--slot 1 " in text


def test_watch_info_other_slot_and_board():
    lines, fits = watch_info.describe(
        *watch_info.parse(response(firmware(20, 0b0100), firmware(20, 0b0101)))
    )
    assert fits
    assert "--slot 0 " in "\n".join(lines)
    assert "getafix_dvt_" in "\n".join(lines)


@pytest.mark.parametrize(
    "running,recovery",
    [
        (firmware(15, 0), firmware(15, 1)),  # Pebble 2 Duo
        (firmware(21, 0b0101), firmware(21, 0b0101)),  # In recovery
        (firmware(21, 0b1100), firmware(20, 0b0101)),  # Boards disagree
    ],
)
def test_watch_info_refuses(running, recovery):
    lines, fits = watch_info.describe(*watch_info.parse(response(running, recovery)))
    assert not fits
    assert "fw install" not in "\n".join(lines)
