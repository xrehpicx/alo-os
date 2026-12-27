# SPDX-FileCopyrightText: 2026 Raj Sharma
# SPDX-License-Identifier: Apache-2.0

"""The alo GATT service next to the Pebble app's session on the same link:
pairing with one press, sessions, Privacy Lock, Ghost Mode, marks kept while
away, recordings with their bar, and what a stranger gets."""

import os
import struct
import time

import pytest
from harness.ble.scanner import Scanner
from pebble_harness import notifications
from pebble_harness.alo import (
    INSUFFICIENT_AUTHENTICATION,
    LOCKED,
    NO_SESSION,
    RECORDING,
    Abort,
    AloApp,
    Op,
    Result,
    make_enso,
    parse_event,
    parse_status,
    wait_state,
    watch_state,
)
from pebble_harness.pairing import WatchPairing
from pebble_harness.ui import TRANSITION_S, Button
from pebble_harness.voice import VoicePhone, assert_session_ends, start

pytestmark = [
    pytest.mark.integration_boards("qemu_pebble/m33"),
    pytest.mark.requires_config("CONFIG_SERVICE_ALO", "CONFIG_SHELL"),
]

FACE_UUID = "a1000001-414c-4f4f-5342-4c45000000f0"
FACE_WINDOW = "alo face"
PROMPT = "alo pairing"
RED = (255, 0, 0)
WAKE_S = 0.3


@pytest.fixture
def watch(dut, prompt):
    """No phone and no alo app paired."""
    prompt("pebble alo_reset")
    pairing = WatchPairing(dut)
    pairing.reset()
    yield pairing
    prompt("pebble alo_reset")
    pairing.reset()


@pytest.fixture
def phone(watch, phones):
    phone = phones().connect()
    watch.close_success()
    return phone


def wait_window(ui, name, timeout=10):
    deadline = time.monotonic() + timeout
    while ui.top_window() != name:
        assert time.monotonic() < deadline, (name, ui.top_window())
        time.sleep(0.2)


def pair(dut, ui, app):
    code = app.start_pairing()
    wait_window(ui, PROMPT)
    assert watch_state(dut)["code"] == code
    time.sleep(TRANSITION_S)
    ui.press(Button.SELECT)
    app.finish_pairing()
    wait_state(dut, paired=1)
    return app


@pytest.fixture
def app(dut, ui, phone):
    """The alo app, paired and with a session, next to the Pebble app."""
    app = pair(dut, ui, AloApp(phone.link))
    status = app.open_session()
    assert status["flags"] & LOCKED == 0
    wait_state(dut, connected=1)
    time.sleep(2)  # The dialog that says so.
    return app


@pytest.fixture
def face(ui, app):
    ui.launch_app(FACE_UUID)
    wait_window(ui, FACE_WINDOW)
    time.sleep(TRANSITION_S)
    return ui


def center(ui):
    width, height = ui.screenshot().size
    return width // 2, height // 2


def wake_and_tap(ui):
    """Tap the watchface as a wearer does, soon after pressing a button that
    does nothing there but wake the screen. A screenshot in between could
    outlast the few seconds it stays awake."""
    point = center(ui)
    ui.press(Button.BACK)
    time.sleep(WAKE_S)
    ui.tap(*point)


def has_bar(ui):
    image = ui.screenshot()
    return image.getpixel((image.width // 2, 2)) == RED


# --- next to the Pebble app -------------------------------------------------


def test_info_before_pairing(dut, phone):
    info = AloApp(phone.link).info()
    assert info["proto"] == 1
    assert info["board"] in (1, 2)
    assert info["length"] == 44
    assert info["state"] == 0b10
    assert info["features"] & 0b11 == 0b11
    assert info["firmware"] == phone.watch_version().version_tag


def test_pebble_services_keep_their_handles(phone):
    """Phones cache them, so the alo service comes after all of them."""
    services = {
        str(s.uuid).upper(): (s.handle, s.end_group_handle)
        for s in phone.link._peer.services
    }
    alo = next(v for k, v in services.items() if "A1000001" in k)
    others = [v for k, v in services.items() if "A1000001" not in k]
    assert any("40000000" in k for k in services), services
    assert all(end < alo[0] for _, end in others), services


def test_pairs_with_one_press(dut, ui, phone):
    app = pair(dut, ui, AloApp(phone.link))
    status = app.open_session()
    assert status["battery"] <= 100
    # Back on the watchface by itself.
    deadline = time.monotonic() + 10
    while ui.modal_stack():
        assert time.monotonic() < deadline
        time.sleep(0.2)
    # And the Pebble app never noticed.
    assert phone.watch_version() is not None
    assert phone.link.is_connected


@pytest.mark.device_types("qemu")
def test_pairs_with_one_tap(dut, ui, phone):
    app = AloApp(phone.link)
    app.start_pairing()
    wait_window(ui, PROMPT)
    time.sleep(TRANSITION_S)
    ui.tap(*center(ui))
    app.finish_pairing()
    wait_state(dut, paired=1)


def test_declined(dut, ui, phone):
    app = AloApp(phone.link)
    app.start_pairing()
    wait_window(ui, PROMPT)
    time.sleep(TRANSITION_S)
    ui.press(Button.BACK)
    assert app.wait_clear(Op.PAIR_ABORT)[1][0] == Abort.DECLINED
    assert watch_state(dut)["paired"] == 0


def test_second_app_cannot_take_over(dut, app, phone):
    """A paired watch does not even ask."""
    app.send_clear(Op.PAIR_START, bytes(64))
    assert app.wait_clear(Op.PAIR_ABORT)[1][0] == Abort.ALREADY_PAIRED
    assert watch_state(dut)["paired"] == 1


def attach_unbonded(device):
    """Connect without ever pairing the link."""
    link = device.link
    link._start_loop()

    async def attach():
        await link._power_on()
        await link._attach(await link._resolve_address())

    link._run(attach(), 60)
    return link


def test_pairing_needs_the_bonded_phone(dut, watch, phones):
    app = AloApp(attach_unbonded(phones()))
    assert app.start_pairing() == INSUFFICIENT_AUTHENTICATION


def test_mac_gets_in_with_the_shared_key(dut, app, phone, phones):
    """Another device of the user, while the phone is away: no pairing of
    any kind, and the phone's bond stays. The phone has a head start."""
    before = dut.prompt("pebble bt bonds")
    phone.disconnect()
    wait_state(dut, connected=0)
    mac = phones(address="F0:BB:1E:00:00:0A", name="Mac")
    guest = AloApp(attach_unbonded(mac), app.key)
    assert guest.open_session() == 3
    # Told to wait, it does not keep the connection from the phone either.
    mac.link.wait_disconnected(5)
    mac.disconnect()
    time.sleep(31)
    guest = AloApp(attach_unbonded(mac), app.key)
    assert guest.open_session()["flags"] & LOCKED == 0
    assert guest.command(Op.LOCK) == Result.OK
    assert not mac.link._connection.is_encrypted
    assert mac.link.read_connectivity().encrypted is False
    mac.disconnect()
    assert dut.prompt("pebble bt bonds") == before
    # The phone comes back as if nothing happened, and learns of the lock.
    phone.connect()
    assert phone.watch_version() is not None
    assert AloApp(phone.link, app.key).open_session()["flags"] & LOCKED


def test_paired_watch_can_be_found_by_the_users_devices(dut, app, phone):
    phone.disconnect()
    time.sleep(1)
    adverts = Scanner(dut.ble_controller).scan(3).values()
    service = bytes.fromhex("0000000045" + "4c42534f4f4c41010000a1")
    assert any(service in r.data for a in adverts for r in a.adverts), [
        r.data.hex() for a in adverts for r in a.adverts
    ]


def test_beacon(dut, watch):
    advert = Scanner(dut.ble_controller).scan(3)
    data = [a for a in advert.values() if a.scan_response is not None]
    assert data, "nothing advertises"
    beacon = [
        bytes(value)
        for a in data
        for kind, value in a.scan_response.ad_structures
        if kind == 0x16
    ]
    assert beacon == [bytes([0xD9, 0xFE]) + b"al" + bytes([1, 1])]


# --- who gets in ------------------------------------------------------------


def test_stranger_gets_nothing(dut, app, phone):
    """Another app on the same phone shares the link, not the key."""
    stranger = AloApp(phone.link, key=os.urandom(32))
    stranger._subscribed = True
    stranger.clear = app.clear
    reason = stranger.open_session()
    assert reason == 2
    # Neither a sealed guess nor a command in the clear does anything.
    stranger.keys = (os.urandom(16), os.urandom(16))
    assert stranger.write(stranger.seal(bytes([Op.LOCK]), counter=99)) == NO_SESSION
    stranger.send_clear(Op.LOCK)
    assert watch_state(dut)["locked"] == 0
    # The app's session is not disturbed.
    assert app.command(Op.STATUS_REQUEST) == Result.OK


def test_replay_is_refused(app):
    frame = app.seal(bytes([Op.STATUS_REQUEST]))
    assert app.write(frame) is None
    assert app.write(frame) == NO_SESSION


def test_malformed(app):
    assert app.command(Op.OFF_THE_RECORD) == Result.UNSUPPORTED
    assert app.command(Op.HAPTIC_ALERT, bytes([0, 1, 0, 0])) == Result.INVALID
    assert app.command(Op.HAPTIC_ALERT, struct.pack("<BB3H", 0, 3, 80, 60, 80)) == 0
    assert app.push_enso(b"\x01" * 60) == Result.INVALID
    assert app.write(b"\x01") is not None
    assert app.command(Op.STATUS_REQUEST) == Result.OK


# --- Privacy Lock and Ghost Mode --------------------------------------------


def today():
    return int(time.time()) // 86400


def push_day(dut, app):
    (day,) = struct.unpack("<I", struct.pack("<I", app_day(app)))
    assert app.push_enso(make_enso([0x15] * 48, day)) == Result.OK
    wait_state(dut, enso=1)


def app_day(app):
    assert app.write(app.seal(bytes([Op.STATUS_REQUEST]))) is None
    return parse_status(app.wait(Op.STATUS))["utc_ms"] // 86400000


def test_lock_wipes_and_only_the_app_unlocks(dut, prompt, app):
    push_day(dut, app)
    assert app.command(Op.LOCK) == Result.OK
    assert wait_state(dut, locked=1)["enso"] == 0
    assert app.push_enso(make_enso([0] * 48, today())) == Result.LOCKED
    assert app.command(Op.UNPAIR) == Result.LOCKED
    status = parse_status(status_of(app))
    assert app.command(Op.UNLOCK, struct.pack("<I", status["epoch"] - 1)) == 4
    assert watch_state(dut)["locked"] == 1
    assert app.command(Op.UNLOCK, struct.pack("<I", status["epoch"])) == Result.OK
    # What was wiped does not come back.
    assert wait_state(dut, locked=0)["enso"] == 0


def status_of(app):
    assert app.write(app.seal(bytes([Op.STATUS_REQUEST]))) is None
    return app.wait(Op.STATUS)


def test_lock_survives_a_restart(dut, prompt, app, phone):
    assert app.command(Op.LOCK) == Result.OK
    phone.disconnect()
    dut.reset()
    assert wait_state(dut, timeout=30, locked=1, paired=1)["connected"] == 0
    phone.connect()
    again = AloApp(phone.link, app.key)
    status = again.open_session()
    assert status["flags"] & LOCKED
    assert again.command(Op.UNLOCK, struct.pack("<I", status["epoch"])) == Result.OK
    wait_state(dut, locked=0)


def test_locked_watch_does_not_pair(dut, ui, phone):
    app = pair(dut, ui, AloApp(phone.link))
    app.open_session()
    assert app.command(Op.LOCK) == Result.OK
    app.send_clear(Op.PAIR_START, bytes(64))
    assert app.wait_clear(Op.PAIR_ABORT)[1][0] == Abort.LOCKED


def test_unpair(dut, app):
    assert app.command(Op.UNPAIR) == Result.OK
    state = wait_state(dut, paired=0)
    assert state["connected"] == 0
    assert app.open_session() == 1


# --- the watchface ----------------------------------------------------------


@pytest.mark.device_types("qemu")
def test_unwoken_touch_is_ignored(dut, face, app):
    """A sleeve on the idle watchface neither records nor marks."""
    time.sleep(8)  # The screen and the session go to sleep.
    x, y = center(face)
    for _ in range(3):
        face.tap(x, y)
        time.sleep(0.7)
    assert watch_state(dut)["recording"] == 0
    assert parse_status(status_of(app))["pending"] == 0


@pytest.mark.device_types("qemu")
def test_tap_records_with_the_bar(dut, face, app):
    assert not has_bar(face)
    wake_and_tap(face)
    started = app.wait(Op.RECORD_STATE)
    stream, recording, _, codec, _, rate, samples = struct.unpack_from(
        "<HBBBBHH", started
    )
    assert (recording, codec, rate, samples) == (1, 1, 16000, 320)
    assert has_bar(face)
    deadline = time.monotonic() + 15
    while len(app.audio) < 20:
        assert time.monotonic() < deadline, len(app.audio)
        time.sleep(0.1)
    assert parse_status(status_of(app))["flags"] & RECORDING

    wake_and_tap(face)
    stopped = app.wait(Op.RECORD_STATE)
    assert stopped[2:4] == bytes([0, 1])
    wait_state(dut, recording=0)
    time.sleep(1)
    assert not has_bar(face)

    expected = 0
    for packet in app.audio:
        got_stream, seq, count = struct.unpack_from("<HIB", packet)
        assert (got_stream, seq) == (stream, expected)
        rest = packet[7:]
        for _ in range(count):
            assert 0 < rest[0] <= 70
            rest = rest[1 + rest[0] :]
        assert not rest
        expected += count


@pytest.mark.device_types("qemu")
def test_tap_stops_the_ask(dut, face, app):
    assert app.command(Op.PHONE_STATE, struct.pack("<H", 0b100)) == Result.OK
    wake_and_tap(face)
    assert len(app.wait(Op.THE_ASK_STOP)) == 22
    assert watch_state(dut)["recording"] == 0


@pytest.mark.device_types("qemu")
def test_bar_stays_over_a_notification(dut, face, app, phone):
    wake_and_tap(face)
    app.wait(Op.RECORD_STATE)
    before = len(app.audio)
    notifications.send(dut, "Hello", title="World")
    deadline = time.monotonic() + 15
    while not face.modal_stack():
        assert time.monotonic() < deadline
        time.sleep(0.2)
    time.sleep(2 * TRANSITION_S)
    assert has_bar(face)
    time.sleep(1)
    assert len(app.audio) > before + 5
    assert watch_state(dut)["recording"] == 1


@pytest.mark.device_types("qemu")
def test_lock_cuts_a_recording(dut, face, app):
    wake_and_tap(face)
    app.wait(Op.RECORD_STATE)
    assert app.command(Op.LOCK) == Result.OK
    wait_state(dut, locked=1, recording=0)
    count = len(app.audio)
    time.sleep(1.5)
    assert len(app.audio) == count
    assert not has_bar(face)
    # And nothing starts while locked.
    wake_and_tap(face)
    time.sleep(1)
    assert watch_state(dut)["recording"] == 0


@pytest.mark.device_types("qemu")
def test_ghost_mode_does_not_record(dut, face, app):
    epoch = parse_status(status_of(app))["epoch"]
    assert app.command(Op.GHOST_MODE, struct.pack("<BI", 1, epoch)) == Result.OK
    wake_and_tap(face)
    time.sleep(1)
    assert wait_state(dut, ghost=1)["recording"] == 0
    epoch = parse_status(status_of(app))["epoch"]
    assert app.command(Op.GHOST_MODE, struct.pack("<BI", 0, epoch)) == Result.OK
    wait_state(dut, ghost=0)


@pytest.mark.device_types("qemu")
def test_call_ends_a_recording(dut, face, app, phone):
    wake_and_tap(face)
    app.wait(Op.RECORD_STATE)
    # An incoming call on the phone control endpoint.
    phone.send(0x21, b"\x04" + bytes(4) + b"\x045551\x04Anna")
    ended = app.wait(Op.RECORD_STATE)
    assert ended[2:4] == bytes([0, 6])
    wait_state(dut, recording=0)
    phone.send(0x21, b"\x09" + bytes(4))


def test_lock_cancels_dictation(dut, prompt, ui, app, phone):
    """Nothing said before the lock is transcribed, and nothing is after."""
    voice = VoicePhone(phone.pebble)
    start(prompt)
    session = voice.wait_session()
    voice.wait_frames(session, 5)
    assert app.command(Op.LOCK) == Result.OK
    time.sleep(1)
    count = len(session.frames)
    since = len(voice.sessions)
    start(prompt)
    refused = voice.wait_session(since=since)
    time.sleep(1)
    assert (len(session.frames), len(refused.frames)) == (count, 0)

    epoch = parse_status(status_of(app))["epoch"]
    assert app.command(Op.UNLOCK, struct.pack("<I", epoch)) == Result.OK
    assert_session_ends(prompt, voice)


def test_quick_launch_actions(dut, ui, app):
    """Each does its thing and leaves."""
    ui.launch_app("a1000001-414c-4f4f-5342-4c45000000f2")
    assert parse_event(app.wait(Op.MARK))["source"] == 0
    time.sleep(3)
    ui.launch_app("a1000001-414c-4f4f-5342-4c45000000f3")
    assert len(app.wait(Op.LOCK)) == 4
    wait_state(dut, locked=1)


def swipe_up(ui):
    from pebble_harness.ui import Swipe

    ui.swipe(Swipe.UP)


def test_mark_is_kept_until_acknowledged(dut, face, app, phone):
    swipe_up(face)
    mark = parse_event(app.wait(Op.MARK))
    assert mark["flags"] == 0
    assert app.command(Op.EVENT_ACK, struct.pack("<I", mark["id"])) == Result.OK
    assert parse_status(status_of(app))["pending"] == 0


def test_mark_away_from_the_phone_arrives_late(dut, face, app, phone):
    phone.disconnect()
    wait_state(dut, connected=0)
    swipe_up(face)
    time.sleep(1)
    dut.reset()
    phone.connect()
    again = AloApp(phone.link, app.key)
    assert again.open_session()["pending"] == 1
    mark = parse_event(again.wait(Op.MARK))
    assert mark["flags"] == 1
    assert again.command(Op.EVENT_ACK, struct.pack("<I", mark["id"])) == Result.OK


def test_enso_on_the_face(dut, face, app):
    before = face.wait_idle()
    push_day(dut, app)
    time.sleep(1)
    after = face.wait_idle()
    assert after.tobytes() != before.tobytes()
