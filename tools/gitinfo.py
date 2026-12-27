# SPDX-FileCopyrightText: 2024 Google LLC
# SPDX-License-Identifier: Apache-2.0
# Modified for alo os by Raj Sharma, 2026.

"""Firmware version information, derived from the git checkout."""

import os
import re
import subprocess
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def _git(*args):
    return subprocess.check_output(["git", *args], text=True).strip()


def alo_os_version():
    """The version of alo os, e.g. '0.1.0', from the ALO_OS_VERSION file."""
    with open(os.path.join(REPO_ROOT, "ALO_OS_VERSION")) as f:
        version = f.read().strip()
    if not re.fullmatch(r"\d+\.\d+\.\d+", version):
        raise ValueError(f"Invalid ALO_OS_VERSION: {version}")
    return version


def alo_os_tag(tag):
    """The version tag of an alo os build made from ``tag``, what git describe
    says of the PebbleOS it is based on: v4.48.0-alo-os-0.1.0-dirty.

    The Pebble app reads the numbers in front. It takes a tag that is not a
    plain release for a build of the user's own, which it does not replace by
    itself, and one that ends with -dirty for one not to announce updates for.
    """
    base = re.match(r"v\d+(\.\d+)*", tag)
    if not base:
        raise ValueError(f"Invalid tag: {tag}")
    return f"{base.group(0)}-alo-os-{alo_os_version()}-dirty"


def get_git_revision():
    # One process for both: the version rule runs on every build.
    timestamp, commit = _git("log", "-1", "--format=%ct%n%h", "HEAD").split("\n")

    try:
        tag = alo_os_tag(_git("describe", "--match", "v[0-9]*"))
    except subprocess.CalledProcessError:
        tag = "v9.9.9-dev"
        print(f"Git tag not found, using {tag}", file=sys.stderr)

    # The tag must follow the documented form. See
    # https://github.com/pebble/tintin/wiki/Firmware,-PRF-&-Bootloader-Versions
    # A fourth numeric component (e.g. v4.9.142.1) is accepted for point
    # releases; it only shows up in TAG and PATCH_VERBOSE_STRING.
    match = re.search(
        r"^v(\d+)(?:\.(\d+))?(?:\.(\d+))?(?:\.(\d+))?(?:(?:-)(.+))?$", tag
    )
    if not match:
        raise ValueError(f"Invalid tag: {tag}")

    # e.g. v2-beta11 => ('2', None, None, None, 'beta11') => ('2', '0', '0')
    version = [x if x else "0" for x in match.groups()]

    # Everything after the minor version, with the patch forced in.
    patch_verbose = str(version[2])
    if match.group(4):
        patch_verbose += "." + version[3]
    if version[4]:
        patch_verbose += "-" + version[4]

    return {
        "TAG": tag,
        "COMMIT": commit,
        "TIMESTAMP": timestamp,
        "MAJOR_VERSION": version[0],
        "MINOR_VERSION": version[1],
        "PATCH_VERSION": version[2],
        "MAJOR_MINOR_PATCH_STRING": ".".join(version[0:3]),
        "PATCH_VERBOSE_STRING": patch_verbose,
        "ALO_OS_VERSION": alo_os_version(),
        "ALO_OS_MAJOR": alo_os_version().split(".")[0],
        "ALO_OS_MINOR": alo_os_version().split(".")[1],
        "ALO_OS_PATCH": alo_os_version().split(".")[2],
    }
