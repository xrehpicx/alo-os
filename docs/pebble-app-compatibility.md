# alo os and the Pebble app

What `alo os` 0.1 means for the Pebble (Repebble) iPhone app, from reading its source: `mobileapp`
at `e806799`, 22 December 2026, with the parts that matter checked again in the released 2.2.0.5.
**None of this was tried with a real iPhone or watch yet.** The emulator tests named below use a
simulated phone.

## 1. Pairing and daily use

| What the app needs | In alo os | Checked by |
| --- | --- | --- |
| Finds the watch by service `FED9`, its name and the manufacturer data | Not changed. 8 unused bytes of the scan response now hold service data, which the app does not read | `test_advertising.py`, `test_beacon` |
| Pairs with a number on both screens | Not changed | `test_pairing.py` |
| Opens PPoGATT on the watch's service `40000000-…` | Not changed, same attribute handles | `test_ppogatt.py`, `test_pebble_services_keep_their_handles` |
| Pebble Protocol: time, notifications, health, music, calls | Not changed | `test_system_endpoints.py`, `test_time_endpoint.py`, `test_blobdb_endpoints.py`, `test_ancs.py`, `test_ams.py` |
| Installs apps and watchfaces, AppMessage, PebbleKit JS | Not changed. **No function was added to the app SDK**: its table is shared with PebbleOS, and a number we take could be another function there | `test_app_install.py`, `test_app_endpoints.py` |
| Reads the version of the firmware | `v4.48.0-alo-os-0.1.0-dirty` fits its pattern, as 4.48.0 | `tools/tests/test_alo_tools.py` |
| Sideloads `.pbz` | Same bundle format, made by the same tools | Bundles compared with those of v4.48.4 |

The `alo` service comes after all others, so that a phone which remembers the watch's services from
before is right about each of them. The watch tells it once that there are new ones, and only for
those handles.

## 2. Updates

Core Devices watches ask Core's server for updates, with the version tag that runs. What the server
answers for a tag it does not know is not public. What the app does with an answer is:

| The app | With alo os | Why |
| --- | --- | --- |
| Installs updates by itself | **No** | The tag ends with `-dirty`, which the app takes for a build of the user's own (`FirmwareUpdateUiTracker`). Also, it only does this for updates that install directly, and those over a development build do not |
| Sends a notification about them | **No** | The same check. **Disable FW update notifications**, under the debug options, turns it off in any case |
| Shows on the watch's page that there is one | It may | Nothing we can change from the watch |

`-dirty` is not pretty. It is the only thing the app looks at. Settings on the watch hides it.

### Which one starts

The watch has two slots, and the bootloader starts the valid one with the higher priority:

- PebbleOS releases have a priority made of their version, in band `0x01`.
- Every other build has the time it was built, in band `0x80`. `alo os` is one of them.

So `alo os` always wins over a release, and the newest `alo os` over an older one. The app knows this
rule. To go back it does not write PebbleOS next to `alo os`, where it would never start: it restarts
the watch into recovery, which **erases both slots**, and installs PebbleOS from there. So the way
back is always open, and is always a full install.

## 3. Before installing on a watch

### Is it dvt or dvt2?

They differ in the vibration motor's driver: AW8623X on `getafix@dvt`, AW86225 on `getafix@dvt2`, at
different addresses. With the wrong one the watch would most likely start but not vibrate. Neither
the Pebble app nor the watch shows which it is. The watch does tell the app, in the platform number
of its version: 20 is `getafix_dvt`, 21 is `getafix_dvt2`.

Ask it, without changing anything:

1. In the Pebble app, turn on the Developer Connection. It shows an IP address.
2. On a computer in the same network: `python tools/alo/watch_info.py --phone ADDRESS`

It prints the board, the slot in use, and the recovery firmware with its board. If the two boards are
not the same, or there is no recovery firmware, it says not to install anything. Believe it.

### Which slot?

The firmware runs in place from flash, so a build only works in the slot it was linked for. An
update goes to the slot that is **not** in use.

| Way | Checks the board | Picks the slot |
| --- | --- | --- |
| Pebble app, **Sideload FW** | Yes, before sending anything | Yes, from a bundle with both |
| `pebble fw install` | **No** | **No**: slot 0 unless told otherwise |

The watch itself checks neither. After a wrong slot, it would fail to start three times and end up
in recovery. That is not dangerous, but it is a full install to get out of. Use the app.

One gap: the app does not know `obelix_pvt2` (platform 22) yet. It takes both such a watch and such a
file for "unknown", and unknown equals unknown. There is also no PebbleOS release for that board to
go back to. Do not install on one.

### What alo os cannot reach

It writes to neither the bootloader nor the recovery partition. `pebble/apps/prf` and the flash
layout are those of upstream, and the bundles have no recovery firmware in them. PebbleOS itself can
install a new recovery firmware if the Pebble app sends one, and still does.

## 4. Based on a development version

`alo os` 0.1 is based on PebbleOS `main` at `70b6c051b`, 1,402 commits after 4.48.0, and not on
release 4.48.4. `obelix@pvt2` and the parts of the touch and microphone code this builds on are only
there. It is what nightly users run, and less tested than a release. Settings written by it are
made to be readable by releases, according to their sources; we did not try going back.
