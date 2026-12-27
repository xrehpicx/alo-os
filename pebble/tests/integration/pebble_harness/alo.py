# SPDX-FileCopyrightText: 2026 Raj Sharma
# SPDX-License-Identifier: Apache-2.0

"""The alo app, as far as the watch can tell: a client of the alo GATT
service written from docs/alo-ble-protocol.md, on the link of a phone or on
one of its own. It shares no code with the firmware, crypto included."""

import hashlib
import hmac
import os
import queue
import re
import struct
import time

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.asymmetric import ec, x25519
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat
from harness.errors import HarnessError, WatchTimeout

UUID = "A1000001-414C-4F4F-5342-4C45000000{:02X}"
SERVICE, CONTROL, AUDIO, ENSO, INFO = (UUID.format(i) for i in range(5))

V1, V2 = 1, 2
CLEAR, SEALED = 0, 1
CHANNEL = {CONTROL: 1, AUDIO: 2, ENSO: 3}
TO_WATCH, FROM_WATCH = 1, 2
NO_SESSION = 0x80
INSUFFICIENT_AUTHENTICATION = 0x05


class Op:
    PAIR_START, PAIR_KEY, PAIR_REVEAL, PAIR_CONFIRM = 1, 2, 3, 4
    PAIR_FINISH, PAIR_DONE, PAIR_ABORT = 5, 6, 7
    AUTH_HELLO, AUTH_CHALLENGE, AUTH_PROOF, AUTH_FAIL = 0x10, 0x11, 0x12, 0x1F
    STATUS_REQUEST, STATUS, PHONE_STATE, LOCK, UNLOCK = 0x20, 0x21, 0x22, 0x23, 0x24
    GHOST_MODE, MARK, STRIKE_THAT, THE_ASK_STOP = 0x25, 0x26, 0x27, 0x28
    HAPTIC_ALERT, RECORD_STATE, RECORD_STOP, UNPAIR = 0x29, 0x2A, 0x2B, 0x2C
    EVENT_ACK, RESULT, ENSO, OFF_THE_RECORD = 0x2D, 0x2E, 0x2F, 0x30
    FELT_ACK, NIGHTSTAND, CONTEXT = 0x31, 0x32, 0x33


class Result:
    OK, UNSUPPORTED, INVALID, LOCKED, STALE, QUIET, FAILED, NOT_WORN = range(8)


class Abort:
    DECLINED, TIMEOUT, LOCKED, ALREADY_PAIRED, MISMATCH = 1, 2, 3, 4, 5


class Phone:
    """Flags of PHONE_STATE."""

    AMBIENT, MEETING, ASK, PAUSED, WATCH_MIC = 1, 2, 4, 8, 16


class Tlv:
    BODY, DOORSTEP = 0x01, 0x02
    TITLE, ARTIST, ALBUM, PLAYING = 0x10, 0x11, 0x12, 0x13
    UNDIVIDED, ALARM, WORKOUT, CALL = 0x20, 0x21, 0x22, 0x23


class Body:
    UNKNOWN, STILL, ON_FEET, WALKING, IN_TRANSIT = 0, 1, 2, 3, 4
    OFF_WRIST, ON_CHARGER = 6, 7


LOCKED, GHOST, RECORDING, CHARGING, QUIET, NEWER, TAKES_LINES = (
    1 << i for i in range(7)
)


def hkdf(ikm, salt, info, length=32):
    prk = hmac.new(salt, ikm, hashlib.sha256).digest()
    return hmac.new(prk, info + b"\x01", hashlib.sha256).digest()[:length]


def mac(key, *parts):
    return hmac.new(key, b"".join(parts), hashlib.sha256).digest()


def nonce(direction, channel, counter):
    return bytes([direction, channel]) + bytes(6) + struct.pack("<I", counter)


def parse_status(p):
    flags, battery, pending, epoch, stream, utc, mono = struct.unpack_from(
        "<HBBIHQQ", p
    )
    assert len(p) in (26, 30)
    extra = {}
    if len(p) == 30:
        extra = {"body": p[26], "listening": p[27]}
        assert p[28:] == bytes(2)
    return extra | {
        "flags": flags,
        "battery": battery,
        "pending": pending,
        "epoch": epoch,
        "stream": stream,
        "utc_ms": utc,
        "mono_ms": mono,
    }


def parse_event(p):
    fields = dict(
        zip(
            ("id", "utc_ms", "mono_ms", "source", "flags"),
            struct.unpack_from("<IQQBB", p),
            strict=True,
        )
    )
    fields["rest"] = p[22:]
    return fields


def parse_context(p):
    """The wall clock and the TLVs, by type."""
    (utc,) = struct.unpack_from("<Q", p)
    tlvs, i = {}, 8
    while i < len(p):
        kind, length = p[i], p[i + 1]
        tlvs[kind] = p[i + 2 : i + 2 + length]
        assert len(tlvs[kind]) == length
        i += 2 + length
    return utc, tlvs


def parse_record_state(p):
    stream, on, reason, codec, _, rate, samples, utc, mono = struct.unpack_from(
        "<HBBBBHHQQ", p
    )
    state = {
        "stream": stream,
        "on": on,
        "reason": reason,
        "codec": codec,
        "rate": rate,
        "samples": samples,
        "utc_ms": utc,
        "mono_ms": mono,
    }
    if len(p) == 28:
        state |= {"kind": p[26], "source": p[27]}
    return state


def make_line(page, text, ttl_min=60):
    return struct.pack("<BBH", page, 0, ttl_min) + text.encode()


def make_enso(beats, day, ttl_min=60, style=0, accent=0xC0):
    return struct.pack("<BBBBIHH", 1, style, accent, 0, day, ttl_min, 0) + bytes(beats)


class AloApp:
    """An alo app on ``link``, a connected ``BleLink``, that speaks version
    ``version`` of the protocol."""

    def __init__(self, link, key=None, version=V2):
        self.link = link
        self.key = key
        self.version = version
        self.clear = queue.Queue()
        self.messages = queue.Queue()
        self.audio = []
        self.raw = []
        self.keys = None
        self._tx = {CONTROL: 0, ENSO: 0}
        self._rx = {CONTROL: 0, AUDIO: 0}
        self._subscribed = False

    # --- transport ----------------------------------------------------------

    def subscribe(self):
        from bumble.core import UUID as BleUuid

        async def run():
            peer = self.link._peer
            services = peer.get_services_by_uuid(BleUuid(SERVICE))
            if not services:
                raise HarnessError("the watch has no alo service")
            await services[0].discover_characteristics()
            for uuid in (CONTROL, AUDIO):
                characteristic = services[0].get_characteristics_by_uuid(BleUuid(uuid))[
                    0
                ]
                await characteristic.subscribe(
                    lambda value, uuid=uuid: self._received(uuid, bytes(value))
                )

        if not self._subscribed:
            self.link._run(run(), 15)
            self._subscribed = True

    def _received(self, uuid, frame):
        self.raw.append((uuid, frame))
        if frame[1] == CLEAR:
            assert frame[0] == (V1 if frame[2] <= Op.PAIR_ABORT else self.version)
            self.clear.put((frame[2], frame[3:]))
            return
        assert frame[0] == self.version
        (counter,) = struct.unpack_from("<I", frame, 2)
        assert counter > self._rx[uuid], "a counter went backwards"
        self._rx[uuid] = counter
        plain = AESGCM(self.keys[1]).decrypt(
            nonce(FROM_WATCH, CHANNEL[uuid], counter), frame[6:], frame[:6]
        )
        if uuid == AUDIO:
            self.audio.append(plain)
        else:
            self.messages.put((plain[0], plain[1:]))

    def write(self, frame, uuid=CONTROL, timeout=30):
        """The ATT error, or None."""
        return self.link.write_value(SERVICE, uuid, frame, timeout)

    def send_clear(self, opcode, payload=b""):
        version = V1 if opcode <= Op.PAIR_ABORT else self.version
        return self.write(bytes([version, CLEAR, opcode]) + payload)

    def seal(self, plain, uuid=CONTROL, counter=None):
        if counter is None:
            self._tx[uuid] += 1
            counter = self._tx[uuid]
        header = bytes([self.version, SEALED]) + struct.pack("<I", counter)
        return header + AESGCM(self.keys[0]).encrypt(
            nonce(TO_WATCH, CHANNEL[uuid], counter), plain, header
        )

    def wait_clear(self, *opcodes, timeout=20):
        try:
            opcode, payload = self.clear.get(timeout=timeout)
        except queue.Empty:
            raise WatchTimeout(f"no clear frame {opcodes}") from None
        assert opcode in opcodes, (opcode, payload.hex())
        return opcode, payload

    def wait(self, opcode, match=None, timeout=15):
        """The next message ``opcode``; the others on the way are dropped."""
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            try:
                found, payload = self.messages.get(timeout=max(remaining, 0.01))
            except queue.Empty:
                raise WatchTimeout(f"no message {opcode:#x}") from None
            if found == opcode and (match is None or match(payload)):
                return payload

    def command(self, opcode, payload=b"", timeout=15):
        """Send a command, and return the result the watch answers with."""
        assert self.write(self.seal(bytes([opcode]) + payload)) is None
        counter = self._tx[CONTROL]
        answer = self.wait(
            Op.RESULT,
            lambda p: p[0] == opcode and struct.unpack_from("<I", p, 2)[0] == counter,
            timeout,
        )
        return answer[1]

    def phone_state(self, *flags):
        return self.command(Op.PHONE_STATE, struct.pack("<H", sum(flags)))

    def context(self, kind, timeout=15):
        """The TLVs of the next CONTEXT that has one of ``kind``."""
        return parse_context(
            self.wait(Op.CONTEXT, lambda p: kind in parse_context(p)[1], timeout)
        )[1]

    def pending(self, opcode):
        """What is there already, without waiting."""
        found = []
        while True:
            try:
                kind, payload = self.messages.get_nowait()
            except queue.Empty:
                return found
            if kind == opcode:
                found.append(payload)

    def push_enso(self, payload):
        assert self.write(self.seal(payload, ENSO), ENSO) is None
        counter = self._tx[ENSO]
        return self.wait(
            Op.RESULT,
            lambda p: p[0] == Op.ENSO and struct.unpack_from("<I", p, 2)[0] == counter,
        )[1]

    # --- pairing ------------------------------------------------------------

    def start_pairing(self):
        """Exchange keys, up to the code both show. Returns it."""
        self.subscribe()
        self._priv = ec.generate_private_key(ec.SECP256R1())
        numbers = self._priv.public_key().public_numbers()
        self._pub = numbers.x.to_bytes(32, "big") + numbers.y.to_bytes(32, "big")
        error = self.send_clear(Op.PAIR_START, self._pub)
        if error is not None:
            return error
        _, payload = self.wait_clear(Op.PAIR_KEY)
        watch_pub, commitment = payload[:64], payload[64:]
        host_nonce = os.urandom(16)
        assert self.send_clear(Op.PAIR_REVEAL, host_nonce) is None
        _, watch_nonce = self.wait_clear(Op.PAIR_REVEAL)
        assert (
            hashlib.sha256(
                b"alo1 commit" + watch_pub + self._pub + watch_nonce
            ).digest()
            == commitment
        )
        peer = ec.EllipticCurvePublicNumbers(
            int.from_bytes(watch_pub[:32], "big"),
            int.from_bytes(watch_pub[32:], "big"),
            ec.SECP256R1(),
        ).public_key()
        self._shared = self._priv.exchange(ec.ECDH(), peer)
        self._transcript = hashlib.sha256(
            b"alo1 pair" + self._pub + watch_pub + host_nonce + watch_nonce
        ).digest()
        digest = hashlib.sha256(b"alo1 code" + self._transcript).digest()
        return int.from_bytes(digest[:4], "big") % 1000000

    def finish_pairing(self):
        """The wearer confirmed: check the watch agrees, and agree."""
        confirm = hkdf(self._shared, self._transcript, b"alo1 confirm")
        _, proof = self.wait_clear(Op.PAIR_CONFIRM)
        assert proof == mac(confirm, b"watch", self._transcript)[:16]
        assert (
            self.send_clear(
                Op.PAIR_FINISH, mac(confirm, b"host", self._transcript)[:16]
            )
            is None
        )
        key = hkdf(self._shared, self._transcript, b"alo1 key")
        _, done = self.wait_clear(Op.PAIR_DONE)
        assert done == mac(key, b"alo1 done", self._transcript)[:16]
        self.key = key
        return key

    # --- session ------------------------------------------------------------

    def open_session(self):
        """Prove to know the watch key, and check that the watch does.
        Returns the watch's status, or the reason it refused."""
        self.subscribe()
        host_nonce = os.urandom(16)
        ephemeral = x25519.X25519PrivateKey.generate()
        host_pub = ephemeral.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
        hello = host_nonce + (host_pub if self.version == V2 else b"")
        assert self.send_clear(Op.AUTH_HELLO, hello) is None
        opcode, payload = self.wait_clear(Op.AUTH_CHALLENGE, Op.AUTH_FAIL)
        if opcode == Op.AUTH_FAIL:
            return payload[0]
        watch_nonce, proof = payload[:16], payload[-16:]
        if self.version == V2:
            watch_pub = payload[16:48]
            secret = (
                ephemeral.exchange(x25519.X25519PublicKey.from_public_bytes(watch_pub))
                + self.key
            )
            salt = hashlib.sha256(
                b"alo2 session" + host_nonce + watch_nonce + host_pub + watch_pub
            ).digest()
            label = b"alo2 "
        else:
            secret, salt, label = self.key, host_nonce + watch_nonce, b"alo1 "
        auth = hkdf(secret, salt, label + b"auth")
        genuine = proof == mac(auth, b"watch")[:16]
        self.keys = (
            hkdf(secret, salt, label + b"to watch", 16),
            hkdf(secret, salt, label + b"from watch", 16),
        )
        self._tx = dict.fromkeys(self._tx, 0)
        self._rx = dict.fromkeys(self._rx, 0)
        assert self.send_clear(Op.AUTH_PROOF, mac(auth, b"host")[:16]) is None
        if not genuine:
            _, payload = self.wait_clear(Op.AUTH_FAIL)
            return payload[0]
        return parse_status(self.wait(Op.STATUS))

    def info(self):
        value = self.link.read_value(SERVICE, INFO)
        proto, board, platform, state, features = struct.unpack_from("<BBBBI", value)
        return {
            "proto": proto,
            "newest": value[11],
            "board": board,
            "platform": platform,
            "state": state,
            "features": features,
            "os": tuple(value[8:11]),
            "firmware": value[12:].rstrip(b"\0").decode(),
            "length": len(value),
        }


def watch_state(dut):
    """What ``pebble alo`` prints on the watch's console."""
    text = " ".join(dut.prompt("pebble alo"))
    state = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", text)}
    return state


def wait_state(dut, timeout=10, **wanted):
    deadline = time.monotonic() + timeout
    while True:
        state = watch_state(dut)
        if all(state.get(k) == v for k, v in wanted.items()):
            return state
        if time.monotonic() > deadline:
            raise WatchTimeout(f"wanted {wanted}, the watch says {state}")
        time.sleep(0.2)


__all__ = [
    "AloApp",
    "InvalidTag",
    "make_enso",
    "make_line",
    "wait_state",
    "watch_state",
]
