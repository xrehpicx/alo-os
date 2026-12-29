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
    CHARGING,
    INSUFFICIENT_AUTHENTICATION,
    LOCKED,
    NEWER,
    NO_SESSION,
    RECORDING,
    TAKES_LINES,
    V1,
    Abort,
    AloApp,
    Body,
    Op,
    Phone,
    Result,
    Tlv,
    make_enso,
    make_line,
    parse_event,
    parse_record_state,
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
    # Version 1 clients stop at anything else.
    assert info["proto"] == 1
    assert info["newest"] == 2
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
    assert app.command(Op.CONTEXT) == Result.UNSUPPORTED
    assert app.command(Op.NIGHTSTAND, b"\x07\x00\x01\x00") == Result.INVALID
    assert app.command(Op.PHONE_STATE, b"\x00\x01") == Result.INVALID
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


# --- version 2 --------------------------------------------------------------


def test_version_1_goes_on_as_it_was(dut, app, phone):
    """An app that was not updated, next to a watch that was."""
    app.version = V1
    old = app
    status = old.open_session()
    # And an app that asked for version 2 but got this was tricked.
    assert status["flags"] & NEWER
    assert "body" not in status
    assert old.phone_state(Phone.AMBIENT) == Result.OK
    assert old.phone_state(Phone.AMBIENT, Phone.PAUSED) == Result.INVALID
    assert old.command(Op.NIGHTSTAND, make_line(0, "Hi")) == Result.UNSUPPORTED
    wear(dut)
    time.sleep(1)
    assert not old.pending(Op.CONTEXT)
    assert wait_state(dut, phone=1)["listening"] == 0


def test_each_session_has_new_keys(app):
    first = app.keys
    assert app.open_session()["flags"] & NEWER == 0
    assert not set(first) & set(app.keys)


def test_strangers_cannot_tire_the_watch(app, phone):
    """Handshakes cost it as much as a pairing."""
    hello = os.urandom(16) + bytes([9]) + bytes(31)
    for _ in range(8):
        app.send_clear(Op.AUTH_HELLO, hello)
        assert app.wait_clear(Op.AUTH_CHALLENGE)
    app.send_clear(Op.AUTH_HELLO, hello)
    assert app.wait_clear(Op.AUTH_FAIL)[1][0] == 3
    # The session that is open is not disturbed.
    assert app.command(Op.STATUS_REQUEST) == Result.OK


# --- on the wrist, played by the console ------------------------------------


def move(dut, x, y, z, noise, seconds):
    samples = int(seconds * 25)
    while samples > 0:
        dut.prompt(f"pebble alo_move {x} {y} {z} {noise} {min(samples, 750)}")
        samples -= 750


def wear(dut):
    """Long enough to be the wearer, and not somebody who picks it up."""
    move(dut, 200, -300, -900, 200, 14)


def table(dut):
    move(dut, 10, 10, -1000, 2, 90)


def raise_arm(dut):
    move(dut, 100, -300, -950, 8, 1)
    move(dut, 100, -970, -150, 8, 1)


def drop_arm(dut):
    move(dut, 980, -50, -100, 8, 1)


ASKING, PAUSED, NOT_PAUSED = 2, 3, 4


def last_note(dut):
    text = " ".join(dut.prompt("pebble alo_notes"))
    return int(text.split("note=")[-1].split()[0])


def glass(dut, what):
    dut.prompt(f"pebble alo_glass {what}")


@pytest.fixture
def wrist(dut, app):
    wear(dut)
    yield app
    dut.prompt("pebble alo_move")


@pytest.fixture
def ambient(dut, wrist):
    assert wrist.phone_state(Phone.AMBIENT) == Result.OK
    return wrist


def test_double_tap_marks_what_is_captured(dut, face, wrist, phone):
    glass(dut, "tap2")
    time.sleep(1)
    assert parse_status(status_of(wrist))["pending"] == 0
    assert wrist.phone_state(Phone.AMBIENT) == Result.OK
    glass(dut, "tap2")
    mark = parse_event(wrist.wait(Op.MARK))
    assert (mark["source"], mark["flags"]) == (2, 0)
    assert wrist.command(Op.EVENT_ACK, struct.pack("<I", mark["id"])) == Result.OK

    # Out of range, it still knows that Ambient is on, and keeps the marks.
    phone.disconnect()
    wait_state(dut, connected=0, captures=1)
    for _ in range(3):
        time.sleep(1.5)  # Within a second, two are one.
        glass(dut, "tap2")
    phone.connect()
    again = AloApp(phone.link, wrist.key)
    assert again.open_session()["pending"] == 3
    assert parse_event(again.wait(Op.MARK))["flags"] == 1


def test_no_double_tap_marks_while_locked(dut, face, ambient):
    assert ambient.command(Op.LOCK) == Result.OK
    glass(dut, "tap2")
    glass(dut, "palm 1500")
    time.sleep(1)
    assert parse_status(status_of(ambient))["pending"] == 0
    assert not ambient.pending(Op.OFF_THE_RECORD)


def test_palm_asks_and_the_phone_decides(dut, ambient):
    glass(dut, "palm 300")
    time.sleep(1)
    assert not ambient.pending(Op.OFF_THE_RECORD)
    glass(dut, "palm 1300")
    assert ambient.wait(Op.OFF_THE_RECORD) == struct.pack("<HBB", 15, 3, 0)
    # Nothing says "Paused" until the phone does.
    time.sleep(2)
    assert last_note(dut) == ASKING
    assert ambient.phone_state(Phone.AMBIENT, Phone.PAUSED) == Result.OK
    time.sleep(1)
    assert last_note(dut) == PAUSED


def test_palm_that_nobody_answers(dut, ambient):
    glass(dut, "palm 1300")
    ambient.wait(Op.OFF_THE_RECORD)
    deadline = time.monotonic() + 40
    while last_note(dut) == ASKING:
        assert time.monotonic() < deadline
        time.sleep(0.5)
    assert last_note(dut) == NOT_PAUSED
    # An answer that comes too late is still the truth, but no surprise buzz.
    assert ambient.phone_state(Phone.AMBIENT, Phone.PAUSED) == Result.OK
    time.sleep(1)
    assert last_note(dut) == NOT_PAUSED


def test_second_palm_while_paused(dut, ui, ambient):
    assert ambient.phone_state(Phone.AMBIENT, Phone.PAUSED) == Result.OK
    glass(dut, "palm 1300")
    time.sleep(1)
    # The phone said so already: it is not asked again.
    assert not ambient.pending(Op.OFF_THE_RECORD)


def test_palm_outside_of_ambient_is_a_palm(dut, wrist):
    glass(dut, "palm 1300")
    time.sleep(1)
    assert not wrist.pending(Op.OFF_THE_RECORD)


def test_raise_records_and_drop_sends(dut, ui, wrist):
    raise_arm(dut)
    started = parse_record_state(wrist.wait(Op.RECORD_STATE))
    assert (started["on"], started["kind"], started["source"]) == (1, 0, 4)
    assert has_bar(ui)
    time.sleep(1)
    drop_arm(dut)
    ended = parse_record_state(wrist.wait(Op.RECORD_STATE))
    assert (ended["on"], ended["reason"]) == (0, 1)
    assert ended["stream"] == started["stream"]
    wait_state(dut, recording=0)


def test_raise_and_drop_in_one_batch_is_nothing(dut, wrist):
    """Told too late, a recording would begin with the arm down."""
    drop_arm(dut)
    dut.prompt("pebble alo_batch")
    time.sleep(1)
    assert watch_state(dut)["recording"] == 0
    assert not wrist.pending(Op.RECORD_STATE)


def test_flick_strikes_the_jot(dut, wrist):
    raise_arm(dut)
    wrist.wait(Op.RECORD_STATE)
    time.sleep(1.5)
    move(dut, 100, -970, -150, 3, 1.2)
    move(dut, 100, 100, -970, 3, 0.2)
    move(dut, 100, -970, -150, 3, 0.3)
    ended = parse_record_state(wrist.wait(Op.RECORD_STATE))
    assert (ended["on"], ended["reason"]) == (0, 7)
    payload = wrist.wait(Op.STRIKE_THAT)
    assert parse_event(payload)["source"] == 5
    (window,) = struct.unpack("<H", payload[22:24])
    assert 1 <= window <= 15


def test_raise_does_nothing_locked_or_off_the_wrist(dut, wrist):
    table(dut)
    raise_arm(dut)
    time.sleep(1)
    assert watch_state(dut)["recording"] == 0
    drop_arm(dut)
    wear(dut)
    assert wrist.command(Op.LOCK) == Result.OK
    raise_arm(dut)
    time.sleep(1)
    assert watch_state(dut)["recording"] == 0


# --- what happens around the wearer -----------------------------------------


def music(phone, title, artist="Daft Punk", album="Discovery", playing=True):
    def pascal(text):
        return bytes([len(text.encode())]) + text.encode()

    phone.send(
        0x20,
        b"\x10" + pascal(artist) + pascal(album) + pascal(title) + bytes(12),
    )
    phone.send(0x20, struct.pack("<BBIIBB", 0x11, int(playing), 1000, 100, 0, 0))


def test_context_only_while_ambient_is_on(dut, wrist, phone):
    music(phone, "Before")
    time.sleep(2)
    assert not wrist.pending(Op.CONTEXT)

    assert wrist.phone_state(Phone.AMBIENT) == Result.OK
    # How things are when it begins.
    assert wrist.context(Tlv.BODY)[Tlv.BODY][0] in (Body.STILL, Body.ON_FEET)
    song = wrist.context(Tlv.TITLE)
    assert song[Tlv.TITLE] == b"Before"
    assert song[Tlv.ARTIST] == b"Daft Punk"
    assert song[Tlv.ALBUM] == b"Discovery"
    assert song[Tlv.PLAYING] == b"\x01"
    music(phone, "One More Time")
    assert wrist.context(Tlv.TITLE)[Tlv.TITLE] == b"One More Time"

    assert wrist.phone_state() == Result.OK
    music(phone, "After")
    time.sleep(2)
    assert not wrist.pending(Op.CONTEXT)


@pytest.mark.parametrize("how", ["lock", "ghost", "pause"])
def test_nothing_is_made_up_for(dut, ambient, phone, how):
    ambient.context(Tlv.BODY)
    epoch = parse_status(status_of(ambient))["epoch"]
    if how == "lock":
        assert ambient.command(Op.LOCK) == Result.OK
    elif how == "ghost":
        ambient.command(Op.GHOST_MODE, struct.pack("<BI", 1, epoch))
    else:
        assert ambient.phone_state(Phone.AMBIENT, Phone.PAUSED) == Result.OK
    music(phone, "A secret")
    # A call too, which rings and ends.
    phone.send(0x21, b"\x04" + bytes(4) + b"\x045551\x04Anna")
    time.sleep(1)
    phone.send(0x21, b"\x09" + bytes(4))
    time.sleep(1)
    music(phone, "Open again")
    time.sleep(1)
    epoch = parse_status(status_of(ambient))["epoch"]
    if how == "lock":
        assert ambient.command(Op.UNLOCK, struct.pack("<I", epoch)) == Result.OK
    elif how == "ghost":
        ambient.command(Op.GHOST_MODE, struct.pack("<BI", 0, epoch))
    assert ambient.phone_state(Phone.AMBIENT) == Result.OK
    time.sleep(2)
    seen = b"".join(ambient.pending(Op.CONTEXT))
    assert b"A secret" not in seen
    assert b"Anna" not in seen
    assert Tlv.CALL not in [p[8] for p in ambient.pending(Op.CONTEXT)]


def test_calls_without_a_name(dut, ambient, phone):
    phone.send(0x21, b"\x04" + bytes(4) + b"\x045551\x04Anna")
    assert ambient.context(Tlv.CALL)[Tlv.CALL] == bytes([1, 0])
    phone.send(0x21, b"\x08" + bytes(4))
    assert ambient.context(Tlv.CALL)[Tlv.CALL] == bytes([2, 0])
    phone.send(0x21, b"\x09" + bytes(4))
    assert ambient.context(Tlv.CALL)[Tlv.CALL] == bytes([3, 0])


def test_undivided_counts_and_says_nothing_else(dut, wrist, phone):
    assert wrist.phone_state(Phone.AMBIENT, Phone.MEETING) == Result.OK
    for _ in range(2):
        notifications.send(dut, "Where are you?", title="Anna")
        time.sleep(1)
    time.sleep(1)
    assert wrist.phone_state(Phone.AMBIENT) == Result.OK
    value = wrist.context(Tlv.UNDIVIDED)[Tlv.UNDIVIDED]
    count, seconds = struct.unpack("<BH", value)
    assert count == 2
    assert 1 <= seconds <= 60
    assert not any(b"Anna" in p for p in wrist.pending(Op.CONTEXT))


# --- a calm line ------------------------------------------------------------


def test_lines_need_a_wrist_and_no_lock(dut, wrist):
    assert wrist.command(Op.NIGHTSTAND, make_line(0, "A quiet day")) == Result.OK
    wait_state(dut, line0=1, line1=0)
    # Taken off: gone at once, and nothing new.
    table(dut)
    wait_state(dut, line0=0)
    assert wrist.command(Op.NIGHTSTAND, make_line(0, "Hi")) == Result.NOT_WORN
    wrist.pending(Op.STATUS)
    wear(dut)
    wrist.wait(Op.STATUS, lambda p: parse_status(p)["flags"] & TAKES_LINES)
    assert watch_state(dut)["line0"] == 0
    assert wrist.command(Op.NIGHTSTAND, make_line(1, "Good morning")) == Result.OK
    wait_state(dut, line1=1)
    assert wrist.command(Op.LOCK) == Result.OK
    wait_state(dut, line1=0)
    assert wrist.command(Op.NIGHTSTAND, make_line(1, "Hi")) == Result.LOCKED


def test_charger_is_told_and_is_no_wrist(dut, wrist):
    dut.set_battery(50, charging=True)
    try:
        status = parse_status(
            wrist.wait(Op.STATUS, lambda p: parse_status(p)["flags"] & CHARGING)
        )
        assert status["body"] == Body.UNKNOWN  # Ambient is off.
        assert wrist.command(Op.NIGHTSTAND, make_line(0, "Rest well")) == Result.OK
        raise_arm(dut)
        time.sleep(1)
        assert watch_state(dut)["recording"] == 0
        assert watch_state(dut)["line0"] == 1
        # Whoever takes it off the charger reads nothing.
        dut.set_battery(100, charging=False)
        wait_state(dut, line0=0)
    finally:
        dut.set_battery(100, charging=False)


def test_battery_is_told_without_being_asked(dut, wrist):
    dut.set_battery(80)
    try:
        wrist.wait(Op.STATUS, lambda p: parse_status(p)["battery"] == 80)
        dut.set_battery(60)
        wrist.wait(Op.STATUS, lambda p: parse_status(p)["battery"] == 60)
    finally:
        dut.set_battery(100)


# --- listening --------------------------------------------------------------

LISTEN = (Phone.AMBIENT, Phone.WATCH_MIC)


def dot_color(ui):
    image = ui.screenshot()
    round_watch = image.width == image.height
    x, y = (image.width // 2, 30) if round_watch else (image.width - 12, 12)
    return image.getpixel((x, y))


@pytest.fixture
def listening(dut, wrist):
    assert wrist.phone_state(*LISTEN) == Result.OK
    wait_state(dut, listening=1, dot=1)
    return wrist


def test_listens_only_when_asked_to(dut, ui, wrist):
    assert wrist.phone_state(Phone.AMBIENT) == Result.OK
    time.sleep(2)
    state = watch_state(dut)
    assert (state["listening"], state["dot"], state["mic"]) == (0, 0, 0)
    assert dot_color(ui) != RED
    assert wrist.phone_state(*LISTEN) == Result.OK
    wait_state(dut, listening=1, dot=1)
    assert dot_color(ui) == RED
    # A quiet room is not sent.
    time.sleep(5)
    assert not wrist.audio
    # Ambient off: the microphone too, and the dot.
    assert wrist.phone_state() == Result.OK
    wait_state(dut, listening=0, dot=0, mic=0)
    time.sleep(1)
    assert dot_color(ui) != RED


def test_speech_is_sent_until_20_seconds_of_quiet(dut, listening):
    dut.prompt("pebble alo_say 4000")
    started = parse_record_state(listening.wait(Op.RECORD_STATE))
    assert (started["on"], started["kind"], started["source"]) == (1, 1, 7)
    assert watch_state(dut)["listening"] == 2
    ended = parse_record_state(listening.wait(Op.RECORD_STATE, timeout=70))
    assert (ended["on"], ended["reason"]) == (0, 8)
    assert ended["stream"] == started["stream"]
    assert ended["mono_ms"] - started["mono_ms"] >= 20000
    # All of it, in order, and in bursts.
    expected = 0
    for packet in listening.audio:
        stream, seq, count = struct.unpack_from("<HIB", packet)
        assert (stream, seq) == (started["stream"], expected)
        expected += count
    # In sound, as the emulator encodes slower than real time and loses some.
    assert 20 < expected * 0.02 < 26
    wait_state(dut, listening=1)


@pytest.mark.parametrize("how", ["lock", "ghost", "table", "charger", "palm"])
def test_what_ends_listening(dut, listening, how):
    dut.prompt("pebble alo_say 60000")
    listening.wait(Op.RECORD_STATE)
    if how == "lock":
        assert listening.command(Op.LOCK) == Result.OK
    elif how == "ghost":
        epoch = parse_status(status_of(listening))["epoch"]
        listening.command(Op.GHOST_MODE, struct.pack("<BI", 1, epoch))
    elif how == "table":
        table(dut)
    elif how == "charger":
        dut.set_battery(50, charging=True)
    else:
        glass(dut, "palm 1200")
    try:
        wait_state(dut, listening=0, dot=0, mic=0)
        ended = parse_record_state(listening.wait(Op.RECORD_STATE))
        assert ended["on"] == 0
        assert ended["reason"] == {"lock": 3, "ghost": 4}.get(how, 9)
        count = len(listening.audio)
        time.sleep(3)
        assert len(listening.audio) == count
        assert watch_state(dut)["mic"] == 0
    finally:
        dut.prompt("pebble alo_say 0")
        dut.set_battery(100, charging=False)


def test_a_jot_takes_the_microphone_and_gives_it_back(dut, ui, listening):
    raise_arm(dut)
    jot = parse_record_state(
        listening.wait(Op.RECORD_STATE, lambda p: parse_record_state(p)["on"])
    )
    assert jot["kind"] == 0
    assert has_bar(ui)
    assert watch_state(dut)["listening"] == 0
    drop_arm(dut)
    wait_state(dut, recording=0)
    wear(dut)
    wait_state(dut, listening=1, dot=1)


def test_dictation_takes_the_microphone(dut, prompt, listening, phone):
    dut.prompt("pebble alo_say 60000")
    listening.wait(Op.RECORD_STATE)
    voice = VoicePhone(phone.pebble)
    start(prompt)
    voice.wait_frames(voice.wait_session(), 5)
    ended = parse_record_state(listening.wait(Op.RECORD_STATE))
    assert (ended["on"], ended["reason"]) == (0, 6)
    dut.prompt("pebble alo_say 0")
    prompt("pebble voice cancel")
    # By itself, once nobody else needs it.
    wait_state(dut, listening=1)


def test_listening_ends_with_the_connection(dut, listening, phone):
    phone.disconnect()
    wait_state(dut, connected=0, listening=0, dot=0, mic=0)
