# alo Bluetooth protocol

Versions 1 and 2, both frozen: 1 with `alo os` 0.1, 2 with 0.2. This is what the `alo` app on iPhone,
iPad and Mac implements to talk to the watch over CoreBluetooth, with nothing of the Pebble app in
between. A change to any byte here needs a new protocol version.

**A 0.2 watch speaks both.** An app written for version 1 works with it as before. Version 2 adds
forward secrecy to the session, and the messages marked **v2** below. The app picks the version when
it opens a session, and everything in that session follows it. What to change in an app that has
version 1 is in [section 13](#13-from-version-1-to-version-2).

The firmware is in `pebble/apps/common/services/alo/`. `pebble/tests/integration/pebble_harness/alo.py`
is a complete client in 300 lines of Python that shares no code with the watch: when this page and
your code disagree with the watch, read that one.

All integers are **little-endian**, except P-256 keys. Lengths are in bytes. `||` joins bytes, and
text in quotes is ASCII with no terminator.

## 1. The service

| Characteristic | UUID | Properties |
| --- | --- | --- |
| Service | `A1000001-414C-4F4F-5342-4C4500000000` | |
| Control | `A1000001-414C-4F4F-5342-4C4500000001` | Write with response, Notify |
| Audio | `A1000001-414C-4F4F-5342-4C4500000002` | Notify |
| Enso Day | `A1000001-414C-4F4F-5342-4C4500000003` | Write with response |
| Info | `A1000001-414C-4F4F-5342-4C4500000004` | Read |

It is the last service in the watch's table. Every service of the Pebble app (Pairing, Battery,
Device Information, reversed PPoGATT) keeps the handles it had, and this one shares nothing with
them but the connection.

### Next to the Pebble app

iOS holds one connection to the watch and shares it between apps, so `alo` and the Pebble app both
use it at the same time. Do not disconnect the watch to "take" it: `cancelPeripheralConnection`
only lets go of your own claim, and that is all you ever need.

That sharing is also why everything below is encrypted by the app. Any app on the phone with the
Bluetooth permission can reach a connected peripheral, write to it and subscribe to it. The
encryption of the link keeps neighbours out. It does not keep other apps out.

### Info

44 bytes, readable by anyone, before pairing too. It says nothing about locks.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | Oldest protocol version it speaks, `1` |
| 1 | 1 | Watch: `1` gabbro (Pebble Round 2), `2` emery (Pebble Time 2) |
| 2 | 1 | Board: `20` getafix_dvt, `21` getafix_dvt2, `18` obelix_pvt, `22` obelix_pvt2 |
| 3 | 1 | State: bit 0 paired with an `alo` user, bit 1 a pairing can be asked for now |
| 4 | 4 | Features: bit 0 touch, 1 microphone, 2 speaker, 3 heart rate, 4 color, 5 round. **v2**: 6 double tap and palm on the glass, 7 motion, 8 double knock on the case, 9 listening while Ambient is on, 10 light sensor |
| 8 | 3 | `alo os` version: major, minor, patch |
| 11 | 1 | Newest protocol version it speaks: `2`, or `0` from a 0.1 watch, which means `1` |
| 12 | 32 | Firmware tag, zero-terminated, e.g. `v4.48.0-alo-os-0.1.0-dirty` |

Read it first. Use the newest version that both sides speak. If byte 0 is higher than any you know,
stop and ask the user to update. Info is not signed: see [the downgrade check](#version-2).

## 2. Finding the watch

**On an iPhone that the Pebble app already paired**, the watch is connected and does not advertise.
Scanning finds nothing. Ask CoreBluetooth for it:

```swift
central.retrieveConnectedPeripherals(withServices: [aloService])
```

If that is empty, try again with `FED9`, the Pebble pairing service: the phone may not have looked
at the watch's services since `alo os` was installed. Then `connect` and `discoverServices`. The
watch tells a bonded phone once that its services changed, so `alo`'s appears without pairing again.

**A watch that is not paired with any phone** advertises as stock PebbleOS does (service `FED9`,
its name, the Pebble manufacturer data). The scan response also has 6 bytes of service data
for `FED9`:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 2 | `61 6C`, "al" |
| 2 | 1 | Oldest protocol version, `1` |
| 3 | 1 | Bit 0: a pairing can be asked for now |

Scan for `FED9` and look at `CBAdvertisementDataServiceDataKey`. The 128-bit service UUID does not
fit next to what the Pebble app needs.

**A paired watch whose phone is away** advertises the 128-bit `alo` service UUID and nothing else.
That is what a Mac or an iPad scans for: `scanForPeripherals(withServices: [aloService])`.

## 3. Frames

One write or one notification is one frame. There is no fragmentation: the longest frame is 244
bytes, and the ATT MTU must be 128 at least. iOS and macOS negotiate more than that by themselves
before your first write.

### Clear frames

Only pairing and opening a session use these.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | Protocol version: `1` for pairing, that of the session for opening one |
| 1 | 1 | Kind, `0` |
| 2 | 1 | Opcode |
| 3 | | Payload |

### Sealed frames

Everything else.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | Protocol version of the session |
| 1 | 1 | Kind, `1` |
| 2 | 4 | Counter |
| 6 | n | Ciphertext |
| 6 + n | 16 | Tag |

AES-128-GCM. The six bytes before the ciphertext are the additional authenticated data. The nonce is
12 bytes:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | Direction: `1` to the watch, `2` from the watch |
| 1 | 1 | Channel: `1` Control, `2` Audio, `3` Enso Day |
| 2 | 6 | Zeros |
| 8 | 4 | Counter, as in the frame |

Each direction of each characteristic counts its own frames, from **1** in every session. A receiver
accepts a counter only if it is higher than the last it accepted there. Gaps are fine.

On Control the plaintext is an opcode and its payload. On Audio and Enso Day it is the payload
alone.

### ATT errors

| Error | Meaning | Do |
| --- | --- | --- |
| `0x05` Insufficient authentication | Pairing needs the phone the watch is bonded with | iOS shows its own pairing dialog; write again after it |
| `0x0D` Invalid length | Not a frame | Fix the client |
| `0x11` Insufficient resources | The ATT MTU is under 128 | Try again: the exchange may not be over |
| `0x80` No session | The frame is not from the open session | Open a session (section 5), then send it again |

`0x80` is what a client gets after the watch restarted or another device of the user took over.
Expect it.

## 4. Pairing

Done once per user, not once per device. It takes one tap on the watch, and leaves both sides with a
32-byte **watch key**.

Pairing only works over an encrypted link to the phone the watch is bonded with. If the watch has
never been paired with the phone, iOS and PebbleOS first do their own pairing, with its own prompt
on the watch. After the Pebble app has paired it, there is only the tap below.

```{mermaid}
sequenceDiagram
  participant A as alo app
  participant W as Watch
  participant U as Wearer
  A->>W: PAIR_START (app public key)
  W->>A: PAIR_KEY (watch public key, commitment)
  A->>W: PAIR_REVEAL (app nonce)
  W->>A: PAIR_REVEAL (watch nonce)
  Note over A,W: Both show the same 6 digits
  U->>W: One tap, or Select
  W->>A: PAIR_CONFIRM
  A->>W: PAIR_FINISH
  Note over W: Saves the watch key
  W->>A: PAIR_DONE
  Note over A: Saves the watch key
```

| Opcode | Name | From | Payload |
| --- | --- | --- | --- |
| `01` | PAIR_START | App | App public key, 64 |
| `02` | PAIR_KEY | Watch | Watch public key, 64; commitment, 32 |
| `03` | PAIR_REVEAL | Both | Nonce, 16 |
| `04` | PAIR_CONFIRM | Watch | Proof, 16 |
| `05` | PAIR_FINISH | App | Proof, 16 |
| `06` | PAIR_DONE | Watch | Proof, 16 |
| `07` | PAIR_ABORT | Both | Reason, 1 |

Keys are P-256, X then Y, big-endian: `rawRepresentation` in CryptoKit. New ones for each attempt.
A is the app's public key, B the watch's, Na and Nb their nonces.

```text
commitment = SHA256("alo1 commit" || B || A || Nb)
transcript = SHA256("alo1 pair" || A || B || Na || Nb)
code       = first 4 bytes of SHA256("alo1 code" || transcript), big-endian, modulo 1000000
shared     = X coordinate of ECDH(own private key, peer public key), 32 bytes, big-endian

confirm    = HKDF-SHA256(key: shared, salt: transcript, info: "alo1 confirm", 32 bytes)
watch key  = HKDF-SHA256(key: shared, salt: transcript, info: "alo1 key", 32 bytes)

PAIR_CONFIRM = first 16 bytes of HMAC-SHA256(confirm, "watch" || transcript)
PAIR_FINISH  = first 16 bytes of HMAC-SHA256(confirm, "host" || transcript)
PAIR_DONE    = first 16 bytes of HMAC-SHA256(watch key, "alo1 done" || transcript)
```

The app **must**:

1. Check the commitment against the revealed nonce before showing the code. Without it, someone in
   the middle could try keys until the codes agree.
2. Show the code as six digits with leading zeros, grouped `805 515` as on the watch, with a way to
   cancel (`PAIR_ABORT`).
3. Check `PAIR_CONFIRM` before sending `PAIR_FINISH`, and `PAIR_DONE` before saving the key.
4. Keep the watch key in the Keychain and nowhere else.

### State machine of the watch

| State | Accepts | Then |
| --- | --- | --- |
| Idle | PAIR_START | Sends PAIR_KEY, waits for the reveal |
| Waiting for the reveal | PAIR_REVEAL | Sends PAIR_REVEAL, shows **"Pair with alo?"** and the code, vibrates twice |
| | PAIR_START | Starts over |
| Waiting for the wearer | A tap or Select | Sends PAIR_CONFIRM, waits for the app |
| | Back | PAIR_ABORT, declined |
| | PAIR_START | PAIR_ABORT, busy: the code on screen does not change |
| Waiting for the app | PAIR_FINISH | Saves the key, sends PAIR_DONE, shows "Connected to alo", goes back to the watchface |

Anything else ends the pairing with `PAIR_ABORT`. So does losing the connection, a minute without an
answer, or a Privacy Lock.

| Reason | Meaning |
| --- | --- |
| 1 | The wearer declined. After three in a row the watch stops asking until they open Settings → alo |
| 2 | Nobody answered within a minute |
| 3 | The Privacy Lock is on: a locked watch never pairs |
| 4 | The watch is already paired. Forget it on the watch or with UNPAIR first |
| 5 | A proof or the order of the messages was wrong |
| 6 | The frame was of version 2. Pairing is version 1 |
| 7 | Another pairing is on screen |
| 8 | The watch could not do it, or not save it |

After `PAIR_DONE`, open a session: pairing does not leave one open.

### One key for all of a user's devices

The watch keeps **one** watch key, for one user. The app that paired sends it to the user's other
devices over the encrypted sync they already have between them (PeerSync). From then on each of them
can open a session with the watch by itself. There is nothing to pair on the Mac or the iPad.

- Never put the key in iCloud key-value storage, a log, a backup of your own or a crash report.
- A device that is removed from the account still knows the key. Pair the watch again to replace it.

## 5. Sessions

Every connection starts without a session. Open one before anything else, with version 2 if the watch
has it.

| Opcode | Name | From | Payload |
| --- | --- | --- | --- |
| `10` | AUTH_HELLO | App | Nonce Na, 16, random |
| `11` | AUTH_CHALLENGE | Watch | Nonce Nb, 16; proof, 16 |
| `12` | AUTH_PROOF | App | Proof, 16 |
| `1F` | AUTH_FAIL | Watch | Reason, 1 |

### Version 1

Payloads are as in the table.

```text
salt       = Na || Nb
auth       = HKDF-SHA256(key: watch key, salt: salt, info: "alo1 auth", 32 bytes)
to watch   = HKDF-SHA256(key: watch key, salt: salt, info: "alo1 to watch", 16 bytes)
from watch = HKDF-SHA256(key: watch key, salt: salt, info: "alo1 from watch", 16 bytes)

AUTH_CHALLENGE proof = first 16 bytes of HMAC-SHA256(auth, "watch")
AUTH_PROOF           = first 16 bytes of HMAC-SHA256(auth, "host")
```

### Version 2

The same four frames, with `2` in their first byte, and a new X25519 key pair on each side for each
session: `Curve25519.KeyAgreement` in CryptoKit, public keys as `rawRepresentation`.

| Opcode | Name | From | Payload |
| --- | --- | --- | --- |
| `10` | AUTH_HELLO | App | Nonce Na, 16; ephemeral public key Ea, 32 |
| `11` | AUTH_CHALLENGE | Watch | Nonce Nb, 16; ephemeral public key Eb, 32; proof, 16 |
| `12` | AUTH_PROOF | App | Proof, 16 |
| `1F` | AUTH_FAIL | Watch | Reason, 1 |

```text
secret     = X25519(own ephemeral private key, peer ephemeral public key), 32 bytes
ikm        = secret || watch key, 64 bytes
salt       = SHA256("alo2 session" || Na || Nb || Ea || Eb)
auth       = HKDF-SHA256(key: ikm, salt: salt, info: "alo2 auth", 32 bytes)
to watch   = HKDF-SHA256(key: ikm, salt: salt, info: "alo2 to watch", 16 bytes)
from watch = HKDF-SHA256(key: ikm, salt: salt, info: "alo2 from watch", 16 bytes)

AUTH_CHALLENGE proof = first 16 bytes of HMAC-SHA256(auth, "watch")
AUTH_PROOF           = first 16 bytes of HMAC-SHA256(auth, "host")
```

The watch key proves who is there, the ephemeral keys keep the past closed. The app **must**:

1. Make a new key pair for each AUTH_HELLO, and forget it, the secret and `ikm` as soon as the three
   keys are there.
2. Stop if the secret is all zeros. CryptoKit throws by itself. The watch refuses such keys with
   reason 2.
3. Check the proof of the challenge before anything else, as in version 1.
4. Do the **downgrade check**. Someone between the app and the watch could claim in Info that the
   watch only has version 1. In a session of version 1, a 0.2 watch sets bit 5 of the STATUS flags,
   which nobody can take away: an app that knows version 2 then ends the session, sends nothing, and
   opens one of version 2. Also remember for each watch that it had version 2, and never go back.

A watch answers eight AUTH_HELLO of version 2 on one connection without a session coming of them,
then reason 3 until the connection ends: each costs it as much as a pairing.

### Both versions

1. Turn notifications on for Control and Audio.
2. Send AUTH_HELLO. Check the proof in the challenge: it shows that this is the user's watch.
3. Send AUTH_PROOF. The watch answers with a sealed **STATUS**, counter 1. The session is open.
4. Send PHONE_STATE, then an Enso Day. Until PHONE_STATE says otherwise, Ambient is off for the watch.

| Reason | Meaning |
| --- | --- |
| 1 | The watch is not paired: forget the key and offer to connect |
| 2 | Wrong proof |
| 3 | Try again in 30 seconds: the phone may be about to come back (section 9), or too many attempts (version 2) |
| 4 | The watch does not speak this protocol version. This answer always carries version 1 |

A failed attempt never disturbs the session that is open. A successful one replaces it. The session
ends with the connection.

## 6. Commands

All on Control, all sealed. The watch answers every command from the app with a RESULT.

| Opcode | Name | From | Payload |
| --- | --- | --- | --- |
| `20` | STATUS_REQUEST | App | None. A STATUS follows |
| `21` | STATUS | Watch | 26 bytes, **v2** 30, below |
| `22` | PHONE_STATE | App | Flags, 2: bit 0 Ambient on, 1 meeting on, 2 The Ask is answering. **v2**: 3 paused, 4 the watch may listen. The rest must be 0 |
| `23` | LOCK | Both | From the app: none. From the watch: lock number, 4 |
| `24` | UNLOCK | App | Lock number, 4 |
| `25` | GHOST_MODE | Both | On, 1; lock number, 4 |
| `26` | MARK | Watch | Event, 28 bytes, below |
| `27` | STRIKE_THAT | Watch | Event, 24 bytes, below |
| `28` | THE_ASK_STOP | Watch | Event, 22 bytes, below |
| `29` | HAPTIC_ALERT | App | Below |
| `2A` | RECORD_STATE | Watch | 26 bytes, **v2** 28, section 7 |
| `2B` | RECORD_STOP | App | None |
| `2C` | UNPAIR | Both | None |
| `2D` | EVENT_ACK | App | Event number, 4 |
| `2E` | RESULT | Watch | Opcode answered, 1; result, 1; counter of the frame answered, 4 |
| `2F` | | | Not sent. Names an Enso Day write in a RESULT |
| `30` | OFF_THE_RECORD | Watch | **v2**. 4 bytes, below |
| `31` | FELT_ACK | | Reserved: the watch answers with result 1 |
| `32` | NIGHTSTAND | App | **v2**. One calm line, below |
| `33` | CONTEXT | Watch | **v2**. Time, 8; TLVs, section 10 |

| Result | Meaning |
| --- | --- |
| 0 | Done |
| 1 | This watch does not know the command |
| 2 | Malformed |
| 3 | The Privacy Lock is on |
| 4 | Stale lock number |
| 5 | Held back by Quiet Time |
| 6 | It could not be done or saved |
| 7 | **v2**. Nobody wears the watch, so it takes no text |

### STATUS

Sent when a session opens and on request. **v2**: also when the charger, `listening` or bit 6 of the
flags changes, and from 0.2.3 on when the battery percentage does. So there is no need to ask for it
again and again: each request costs the watch two notifications.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 2 | Flags: bit 0 locked, 1 Ghost Mode, 2 recording, 3 charging, 4 Quiet Time, 5 the watch also speaks a newer version than this session's. **v2**: 6 the watch takes a line of text (NIGHTSTAND) |
| 2 | 1 | Battery, percent |
| 3 | 1 | Events waiting for an EVENT_ACK |
| 4 | 4 | Lock number |
| 8 | 2 | Recording, 0 for none |
| 10 | 8 | Wall clock, milliseconds since 1970, UTC |
| 18 | 8 | Uptime, milliseconds |
| 26 | 1 | **v2**. Body, as in CONTEXT. `0` unless Ambient is on: it is as private as the rest |
| 27 | 1 | **v2**. Listening: `0` off, `1` for speech, a tenth of each second, `2` speech is being sent |
| 28 | 2 | **v2**. Reserved, `0` |

### PHONE_STATE

Send it when a session opens and with every change. A lost connection or a lock ends all of it. Only
marks remember for four hours that Ambient or a meeting was on when the connection was lost.

- **Bit 0, Ambient on.** Only while it is set does a watch say anything of the day (section 10).
- **Bit 3, paused** (**v2**). Set it together with bit 0 for as long as Ambient is paused, whoever
  paused it. This is the only thing that makes the watch say **"Paused"**.
- **Bit 4, the watch may listen** (**v2**). A consent of its own: with bit 0 and without bit 3, the
  watch turns its microphone on for speech (section 7). Leave it out while the phone hears the room
  well itself.

### OFF_THE_RECORD

**v2**. The wearer, or the watch, asks for Ambient to be paused.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 2 | Minutes. `0`: the watch no longer needs the pause it asked for |
| 2 | 1 | Source: 3 a palm on the screen, 7 the watch itself |
| 3 | 1 | Reserved, `0` |

- **Source 3**, 15 minutes: a palm rested on the screen for one to four seconds. Pause now, then send
  PHONE_STATE with bit 3 set. The watch stopped listening before it asked, but it says "Paused", with
  a thud, only once that arrives. After 8 seconds without it, it says "Not paused". If the app cannot
  pause, it must not set the bit.
- **Source 7**, 60 minutes, sent again every 50 while it lasts, and `0` minutes when it is over. The
  watch does not say why. Do not guess, store or show a reason. If the user resumes Ambient by hand
  meanwhile, that wins on the phone; the watch still does not listen.

### NIGHTSTAND

**v2**. One line of text for a page of the watch.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | Page: `0` nightstand, `1` first light |
| 1 | 1 | Reserved, `0` |
| 2 | 2 | Minutes until it is gone, 1 to 1440 |
| 4 | 0 to 80 | UTF-8, no control characters. Nothing takes the line away |

- **Nightstand** shows when the watch is on the charger between 20:00 and 4:00, and stays until it is
  taken off or a button is pressed.
- **First light** shows once a day, for 12 seconds, when the wearer gets up between 4:00 and 12:00.
- The watch takes a line only while someone wears it or it is on the charger: bit 6 of the STATUS
  flags. The answer is result 7 otherwise.
- The lines are wiped when the watch comes off the wrist or off the charger, locks, restarts or is
  unpaired. **Send them again whenever bit 6 goes from 0 to 1.**
- With the lock on, or its state unknown, there is only the closed ring and the time.

### Privacy Lock

The watch can lock. It cannot unlock: there is no button for it.

- **LOCK from the app** locks the watch.
- **LOCK from the watch** means that the wearer locked it. Lock the app too. If the app was away, it
  finds bit 0 set in the STATUS of the next session instead, which means the same.
- **UNLOCK** only after the user unlocked `alo` itself, e.g. with Face ID. Send the lock number of
  the last STATUS, LOCK or GHOST_MODE. The watch counts up each time it locks, so an unlock that
  crosses a new lock is refused with result 4. Ask for the status, and ask the user again.

What the lock does on the watch, before the RESULT is sent:

- A recording stops, its last packet is wiped, and no app can start the microphone.
- The Enso Day, the watch's own ink for it, the lines, what waits to be sent of section 10 and the
  phone state are wiped. They do not come back with the unlock: send them again.
- Watchfaces get no touches, pairing is refused, and the watch cannot be made to forget `alo`.
- It is written to flash. It survives restarts, an empty battery and airplane mode. If the watch
  cannot read whether it is locked, it is locked. If flash refuses the write, the result is 6: the
  watch is locked all the same and keeps trying, but could come back unlocked if it restarts first.
  Check the next STATUS, and send LOCK again.

Marks are refused while locked. STRIKE_THAT works.

### Ghost Mode

Nothing is recorded. Either side can turn it on. Turning it **off** is the app's: when the wearer
asks on the watch, the app gets `GHOST_MODE` with on = 0 as a request. If the user may, it answers
with a GHOST_MODE command that has on = 0 and the current lock number.

### Events

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | Event number |
| 4 | 8 | Wall clock, milliseconds since 1970, UTC |
| 12 | 8 | Uptime, milliseconds |
| 20 | 1 | Source: 0 button, 1 touch, 2 double tap on the glass. **v2**: 3 palm, 4 raised arm, 5 flick, 6 double knock on the case, 7 the watch itself. A session of version 1 gets the closest of 0 to 2 |
| 21 | 1 | Bit 0: late, it happened with no session open |
| 22 | 2 | MARK: recording, 0 for none. STRIKE_THAT: seconds to forget: 60, or as long as the jot was that a flick struck |
| 24 | 4 | MARK: number of the next audio frame when it happened |

The watch keeps up to 16 on flash, through restarts, until each is acknowledged. It sends the ones
that wait after the STATUS of every session. **Do the work first, then send EVENT_ACK.** An event may
come twice: go by its number. When there are too many, the oldest mark goes. A strike goes last.

- **MARK**: keep this moment. A double tap marks only while Ambient, a meeting or a recording is on,
  or was up to four hours ago when the phone went out of range. The stream may be one of Ambient.
- **STRIKE_THAT**: forget everything captured in the `seconds` before its wall clock time, on every
  device, wherever it was recorded. It may arrive hours later. It still means that minute.
- **THE_ASK_STOP**: stop the answer now. It is only sent with a session open. On the `alo` watchface
  a tap means this, and not a recording, while bit 2 of PHONE_STATE is set: clear it when done.

### HAPTIC_ALERT

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | `0`. **v2**: `1` if it is urgent. While the wearer types, the watch plays one faint tick in place of anything else |
| 1 | 1 | Number of durations, 1 to 10 |
| 2 | 2 each | Milliseconds, 1 to 1000. They alternate on and off, starting with on |

5 seconds at most in all. A double buzz is `29 00 03 50 00 3C 00 50 00`.

### UNPAIR

From the app: the watch answers, then erases the key, its events and the Enso Day. While it is
locked it refuses, with result 3: unlock first. From the watch:
the wearer chose Forget alo. Delete the key on every device. The bond of the link stays, as the
Pebble app uses it.

## 7. Recording

**There is no command that starts a recording.** Only the wearer can, on the watch: right after
touching it or pressing a button, or by bringing it to the mouth. The app can only stop it. What the
watch hears by itself while Ambient is on is [below](#listening-while-ambient-is-on).

The microphone starts once a frame with the red REC bar has reached the display and the watch
clicked, and the bar is over everything until it stops, notifications included. No click, no
recording. A recording goes on under a notification. A phone
call, dictation, the Privacy Lock, Ghost Mode and losing the connection end it.

RECORD_STATE comes at the start, before any audio, and at the end:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 2 | Recording, never 0 |
| 2 | 1 | 1 started, 0 ended |
| 3 | 1 | Why it ended |
| 4 | 1 | Codec: `1` Speex wideband |
| 5 | 1 | Speex bitstream version, `4` |
| 6 | 2 | Sample rate, 16000 |
| 8 | 2 | Samples per frame, 320: 20 ms |
| 10 | 8 | Wall clock, milliseconds since 1970, UTC |
| 18 | 8 | Uptime, milliseconds |
| 26 | 1 | **v2**. What it is: `0` a recording of the wearer, `1` speech heard while Ambient is on |
| 27 | 1 | **v2**. Source, as in an event: 0, 1, 4 or 7 |

| Reason | Meaning | Do |
| --- | --- | --- |
| 1 | Stopped on the watch | Keep it |
| 2 | RECORD_STOP | Keep it |
| 3 | Privacy Lock | **Discard it** |
| 4 | Ghost Mode | Keep what came before |
| 5 | The session ended. The message rarely arrives | Keep it |
| 6 | A call, dictation, or a microphone that failed | Keep it |
| 7 | **v2**. The wearer struck it with a flick | **Discard it**. A STRIKE_THAT follows |
| 8 | **v2**. Ambient: nobody spoke for 20 seconds | Keep it |
| 9 | **v2**. Ambient: the watch may not listen any longer | Keep what came |

A session of version 1 gets reason 1 in place of 7, and the STRIKE_THAT.

Audio packets, sealed, on the Audio characteristic:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 2 | Recording |
| 2 | 4 | Number of the first frame in it, from 0 |
| 6 | 1 | Frames in it: 3, fewer in the last packet. Up to 8 in a stream of Ambient. Go by this number |
| 7 | | Each frame: length, 1; Speex data |

Decode each frame with one Speex wideband decoder (mono, 16-bit) kept for the whole recording. Frame
n starts n × 20 ms after the wall clock in RECORD_STATE. When numbers are missing, the link was too
slow: fill the gap with the decoder's concealment, so that marks stay in place. Audio takes about 2
KB/s. The watch asks for a 15 ms connection interval while it records.

### Listening while Ambient is on

**v2**, on watches with feature bit 9. The watch listens by itself only while **all** of this is true.
It looks again with every 20 ms of sound, and what it does not know counts against it:

- The session is of version 2, and the last PHONE_STATE has bits 0 and 4 and not bit 3.
- No Privacy Lock and no Ghost Mode.
- Something showed that a wrist is in it, the wearer is awake, and it is not on the charger.
- The wearer did not take it off the record in the last 15 minutes.
- A frame with a **red dot** has reached the display. The dot is over everything until the microphone
  is off for good. The watch clicks once when it begins.

It listens for 100 ms each second. When someone speaks, it sends RECORD_STATE with kind 1, then all
it hears until 20 seconds after the last speech, then RECORD_STATE with reason 8, and goes back to
100 ms each second. The first word after a silence can be cut, by up to a second. The audio is that of
a recording, but it comes in bursts of about six seconds: the wall clock of the start and the frame
numbers place it, not when it arrives. A recording, a call, dictation and any app take the microphone
from it.

When the lock, or anything else, ends it, what was not sent yet is wiped and never sent.

## 8. Enso Day

One write, 60 bytes sealed into 82. It draws the ring on the `alo` watchface.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | Format, `1` |
| 1 | 1 | Style: 0 thickness follows the level, 1 thin, 2 full |
| 2 | 1 | Color of tone 0: `0b11RRGGBB` |
| 3 | 1 | Reserved, `0` |
| 4 | 4 | The day: days since 1970-01-01 in the watch's time zone |
| 8 | 2 | Minutes until it is stale, 1 to 1440 |
| 10 | 2 | Reserved, `0` |
| 12 | 48 | One byte per half hour from midnight: tone in the high four bits, level in the low four |

Tone 0 is the accent color and 1 to 15 are fixed colors of the watch. Level 0 is an empty beat.

There is no room for a word, a name or a number, on purpose, and the watch refuses a payload with
anything in the reserved bytes. Do not encode a count in the levels: they are for "more" and "less".

The ring disappears, and only the time is left, when it is stale, when the day is over, when the
watch locks or restarts, and when it is unpaired. It stays when the phone is only out of range, until
it is stale: use 60 minutes, and send it again every 30 or when it changes.

## 9. The Mac and the iPad

The watch has **one** connection. The phone that carries its notifications comes first.

- While the iPhone is connected, the Mac does not see the watch. It gets everything through the
  iPhone, over PeerSync.
- When the iPhone is away, a Mac with the watch key finds the watch (section 2), connects, and opens
  a session as in section 5. For 30 seconds after the phone left, AUTH_HELLO is refused with reason
  3 and the watch ends the connection: the phone usually comes right back. Try again after that.
- After 10 minutes the watch ends the Mac's connection and waits for the phone again. If the phone
  is still away 30 seconds later, the Mac may come back.

The Mac must **not** pair the link. The watch keeps a single Bluetooth bond, and a second one would
replace the iPhone's and cut the Pebble app off. Nothing in this service needs an encrypted link for
that reason: the frames themselves are sealed. If macOS shows a pairing dialog, something asked
for a characteristic of the Pebble services. Only touch the ones in section 1.

## 10. Context

**v2**. What the watch knows anyway, for the app to make sense of the day. It keeps no log: an item is
sent when it happens or never.

- Only while PHONE_STATE has bit 0 and not bit 3, in a session of version 2, without a lock and out of
  Ghost Mode. This is checked when it happens and once more when it is sent.
- Whatever happens at another time is dropped, and **never** made up for. A lock, Ghost Mode, a pause,
  taking the watch off or losing the connection also wipes what waits.
- There is no EVENT_ACK for it. At most 6 items wait for the radio, and the oldest goes first.

The payload is the wall clock, 8 bytes of milliseconds since 1970, UTC, then TLVs: type, 1; length, 1;
value. Skip types you do not know. A TLV may be missing, and a longer value than below has new fields
at its end.

| Type | Name | Value |
| --- | --- | --- |
| `01` | Body | State, 1. Sent with each change, and once when Ambient begins |
| `02` | Doorstep | 1: a walk of three minutes or more ended, and the light with it. `1` darker, most likely in through a door, `2` brighter |
| `10` | Title | UTF-8, at most 63 bytes, cut at a whole character |
| `11` | Artist | As the title |
| `12` | Album | As the title |
| `13` | Playing | `1` playing, with the three above; `0` it stopped, alone |
| `20` | Undivided | Notifications nobody touched while someone spoke or a meeting was on, 1; how long that was in seconds, 2. Sent when it ends, and only if there were any |
| `21` | Up after an alarm | Times it rang, 1: more than one is snoozes; minutes since the first, 2 |
| `22` | Workout | `1` started, `2` paused, `3` resumed, `4` ended, 1; kind, 1: `0` open, `1` walk, `2` run; seconds without the pauses, 4 |
| `23` | Call | `1` rings, `2` answered, `3` ended, `4` missed, `5` stopped ringing, 1; `0` incoming, `1` outgoing, 1 |

| Body | Meaning |
| --- | --- |
| 0 | Unknown, as after a restart. Treat it as 6 |
| 1 | Still |
| 2 | On their feet |
| 3 | Walking |
| 4 | In transit: it vibrates, and nobody takes a step |
| 5 | Never sent. The watch knows when the wearer sleeps, and says only OFF_THE_RECORD with source 7 |
| 6 | Off the wrist |
| 7 | On the charger |

- **Who** is never in it: no app and no sender of a notification, no name or number of a call. There
  is no way to ask for them either.
- **Calls with an iPhone** are told by its notifications. When one stops ringing, iOS does not say why:
  the watch sends `5`, not a guess, and no end. `2` comes only if it was answered on the watch.
- Doorstep needs feature bit 10. No sample of any sensor leaves the watch.

## 11. What this protects, and what it does not

- **A neighbour, or another app on the phone**, cannot read a frame, make one up, replay one, or
  start a session. What they can do is read Info, and see that frames pass and how long they are.
- **Someone in the middle of the pairing** has one chance in a million to show the same code. The
  wearer has to compare it: the code is the protection.
- **A lost watch** has no transcripts, names or audio on it. It has the watch key, in flash that is
  not encrypted. Unpair it, or pair again, and the key is worth nothing.
- **Old traffic is safe from a stolen key in version 2.** Its session keys need a secret that both
  sides forget at once. In version 1 they come from the watch key and the two nonces alone, so who
  records the radio today and takes the key tomorrow can read it, if the link was not encrypted: with
  a Mac. Never use version 1 with a watch that has version 2.
- **A stolen key still opens new sessions**, in both versions, and lets its owner sit in the middle of
  one. Pair the watch again to replace it.
- **The key does not tell devices apart.** Whoever has it is the user.

## 12. Test vectors

Private keys are 32 bytes of `01` for the app and of `02` for the watch, Na is `10 11 … 1F` and Nb
is `20 21 … 2F`.

```text
A             6ff03b949241ce1dadd43519e6960e0a85b41a69a05c328103aa2bce1594ca16
              3c4f753a55bf01dc53f6c0b0c7eee78b40c6ff7d25a96e2282b989cef71c144a
B             550f471003f3df97c3df506ac797f6721fb1a1fb7b8f6f83d224498a65c88e24
              136093d7012e509a73715cbd0b00a3cc0ff4b5c01b3ffa196ab1fb327036b8e6
commitment    67e0721f2ac3787749850bbec89fdf7841b2b5f3ff260e5a0f641bdfdb22f541
shared        eb459a6b30d70eb4c0ddcd34ea96ed59e8f8d1843c22dd895ab603aa13d9a81d
transcript    12fe7a65e1b64226b2e8919d09eebe4ebb4bd10ee8eb9de03e8d81c60e9fb6bb
code          805515
PAIR_CONFIRM  0777c17caf595d2038c4fd1c8d07caaf
PAIR_FINISH   2793590df334ffecfa4b64feb483d75c
watch key     a27834b56cd09fc9e9390b4d13a76dc80c1a7b276fdb281a9a6cc36cf5911445
PAIR_DONE     dd2531825552c3a710db2e638ae4dbbd
```

A session of version 1, with the watch key `00 01 … 1F` and the same nonces:

```text
auth             b672d8afe2aad5425376c802c5f5c52871a9dd49171b54f01065bc3be9f56906
to watch         965a6aa61500477bb29dd0bfaa96879e
from watch       1bb17f6ae4a4df15e078fa3404d61f4f
AUTH_CHALLENGE   0f141bc37461b7216f77421b2bb67b9d (the proof)
AUTH_PROOF       636c560359394043b59dac5bdc425547
LOCK, counter 1  010101000000400a3a8528dbda5c9b923738d1000afffc
```

An Enso Day with 47 empty beats, then tone 1 at level 5; day 20449, 60 minutes, accent `C0`,
counter 1:

```text
payload  0100c000e14f00003c000000000000000000000000000000
         000000000000000000000000000000000000000000000000
         000000000000000000000015
frame    010101000000c1efcd2f945ff68dc4c787990e038b3b2a668981cecbf92f009b
         f4ae969398870630b603adf582206cf368921056d841b4f23b5a64db5ad5e743
         439ce97fea814624e6b0d2647f8ee6ddd025
```

A session of version 2, with the same watch key and nonces. The private key of the app is 32 bytes of
`03`, that of the watch is `30 31 … 4F`:

```text
Ea               5dfedd3b6bd47f6fa28ee15d969d5bb0ea53774d488bdaf9df1c6e0124b3ef22
Eb               34e42d4af5ef94a07a3a84201b889d4cd1a743cb27b11b6a10438a8feb8e5847
secret           a6b25e31c0fd123ebb0d0bd0566b047f520844eeeee0821c6c614f34257a8662
salt             9033de2eb5b97c94b1e3bffb2e09e4c1aedcfa80898934770f66087920f5ce42
auth             a04f51b49789d8b2a7ee59b648155c6e278d313b061e4afd44756d4ec3154533
to watch         786626638715c40ad56bd250488b55c4
from watch       a9b5dd8b1fa950bdb0f9115207258da4
AUTH_CHALLENGE   8d46da5611d78c1dbbeb7c02eeaac6f4 (the proof)
AUTH_PROOF       87d4333749e0ef8d11a9e7808cca4890
LOCK, counter 1  0201010000000858545fa484b77ff40d282c4f741b7317
```

## 13. From version 1 to version 2

For an app that has version 1:

1. Read byte 11 of Info. `2`: open the session as in section 5, version 2, and put `2` in the first
   byte of every sealed frame. The watch key stays: nobody has to pair again.
2. Check bit 5 of the STATUS flags whenever a session of version 1 opens.
3. Accept a STATUS of 30 bytes and a RECORD_STATE of 28. STATUS now comes without being asked for.
4. Send PHONE_STATE with bit 3 while paused, and bit 4 if the watch should listen.
5. Answer OFF_THE_RECORD by pausing, then with PHONE_STATE.
6. Take CONTEXT, reasons 7 to 9, kind 1, sources 3 to 7 and result 7.
7. Send lines with NIGHTSTAND, if there is something calm to say.

Pairing, frames, nonces, counters, events, the Enso Day and section 9 did not change.

## 14. Signed releases

Not part of the protocol: what the app wants of a release before it puts `alo os` on a watch.

A release has the four `normal_<board>_v…-alo-os-X.Y.Z….pbz` files, and:

| File | What |
| --- | --- |
| `SHA256SUMS` | A line for each file: its SHA-256 in hex, two spaces, its name |
| `SHA256SUMS.sig` | 64 bytes: the Ed25519 signature (RFC 8032, no prehash, no context) over the exact bytes of `SHA256SUMS`. Raw: no Base64, no line break |

The app checks the signature with this public key, which is built into it, before it reads the list:

```text
8f8f188334616b3f16d8b11f3635f04cc9ddfc5d9d3d131fdc9bd238ad9a56ff
```

Without a good signature it downloads no firmware and installs none. So sign a release after its last
file is there, and sign again if any of them changes. In a checkout of the app:

```shell
swift scripts/sign-alo-os-manifest.swift ~/projects/alo-os/dist/alo-os-0.2.0/SHA256SUMS
```

It wants every file on the list to be there and to add up. The private key is in
`~/.alo-signing/alo-os-ed25519.key` and never in a repository. Then upload the four files,
`SHA256SUMS` and `SHA256SUMS.sig` to the same release.
