# alo Bluetooth protocol

Version 1, frozen for `alo os` 0.1. This is what the `alo` app on iPhone, iPad and Mac implements to
talk to the watch over CoreBluetooth, with nothing of the Pebble app in between. A change to any
byte here needs a new protocol version.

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
| 0 | 1 | Protocol version, `1` |
| 1 | 1 | Watch: `1` gabbro (Pebble Round 2), `2` emery (Pebble Time 2) |
| 2 | 1 | Board: `20` getafix_dvt, `21` getafix_dvt2, `18` obelix_pvt, `22` obelix_pvt2 |
| 3 | 1 | State: bit 0 paired with an `alo` user, bit 1 a pairing can be asked for now |
| 4 | 4 | Features: bit 0 touch, 1 microphone, 2 speaker, 3 heart rate, 4 color, 5 round |
| 8 | 3 | `alo os` version: major, minor, patch |
| 11 | 1 | Reserved, `0` |
| 12 | 32 | Firmware tag, zero-terminated, e.g. `v4.48.0-alo-os-0.1.0-dirty` |

Read it first. If byte 0 is not a version you know, stop and ask the user to update.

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
| 2 | 1 | Protocol version |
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
| 0 | 1 | Protocol version, `1` |
| 1 | 1 | Kind, `0` |
| 2 | 1 | Opcode |
| 3 | | Payload |

### Sealed frames

Everything else.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | Protocol version, `1` |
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
| 6 | Reserved |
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

Every connection starts without a session. Open one before anything else.

| Opcode | Name | From | Payload |
| --- | --- | --- | --- |
| `10` | AUTH_HELLO | App | Nonce Na, 16, random |
| `11` | AUTH_CHALLENGE | Watch | Nonce Nb, 16; proof, 16 |
| `12` | AUTH_PROOF | App | Proof, 16 |
| `1F` | AUTH_FAIL | Watch | Reason, 1 |

```text
salt       = Na || Nb
auth       = HKDF-SHA256(key: watch key, salt: salt, info: "alo1 auth", 32 bytes)
to watch   = HKDF-SHA256(key: watch key, salt: salt, info: "alo1 to watch", 16 bytes)
from watch = HKDF-SHA256(key: watch key, salt: salt, info: "alo1 from watch", 16 bytes)

AUTH_CHALLENGE proof = first 16 bytes of HMAC-SHA256(auth, "watch")
AUTH_PROOF           = first 16 bytes of HMAC-SHA256(auth, "host")
```

1. Turn notifications on for Control and Audio.
2. Send AUTH_HELLO. Check the proof in the challenge: it shows that this is the user's watch.
3. Send AUTH_PROOF. The watch answers with a sealed **STATUS**, counter 1. The session is open.
4. Send PHONE_STATE, then an Enso Day.

| Reason | Meaning |
| --- | --- |
| 1 | The watch is not paired: forget the key and offer to connect |
| 2 | Wrong proof |
| 3 | Try again in 30 seconds: the phone may be about to come back (section 9) |
| 4 | The watch does not speak this protocol version |

A failed attempt never disturbs the session that is open. A successful one replaces it. The session
ends with the connection.

## 6. Commands

All on Control, all sealed. The watch answers every command from the app with a RESULT.

| Opcode | Name | From | Payload |
| --- | --- | --- | --- |
| `20` | STATUS_REQUEST | App | None. A STATUS follows |
| `21` | STATUS | Watch | 26 bytes, below |
| `22` | PHONE_STATE | App | Flags, 2: bit 0 Ambient on, 1 meeting on, 2 The Ask is answering. The rest must be 0 |
| `23` | LOCK | Both | From the app: none. From the watch: lock number, 4 |
| `24` | UNLOCK | App | Lock number, 4 |
| `25` | GHOST_MODE | Both | On, 1; lock number, 4 |
| `26` | MARK | Watch | Event, 28 bytes, below |
| `27` | STRIKE_THAT | Watch | Event, 24 bytes, below |
| `28` | THE_ASK_STOP | Watch | Event, 22 bytes, below |
| `29` | HAPTIC_ALERT | App | Below |
| `2A` | RECORD_STATE | Watch | 26 bytes, section 7 |
| `2B` | RECORD_STOP | App | None |
| `2C` | UNPAIR | Both | None |
| `2D` | EVENT_ACK | App | Event number, 4 |
| `2E` | RESULT | Watch | Opcode answered, 1; result, 1; counter of the frame answered, 4 |
| `2F` | | | Not sent. Names an Enso Day write in a RESULT |

| Result | Meaning |
| --- | --- |
| 0 | Done |
| 1 | This watch does not know the command |
| 2 | Malformed |
| 3 | The Privacy Lock is on |
| 4 | Stale lock number |
| 5 | Held back by Quiet Time |
| 6 | It could not be done or saved |

### STATUS

Sent when a session opens and on request.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 2 | Flags: bit 0 locked, 1 Ghost Mode, 2 recording, 3 charging, 4 Quiet Time |
| 2 | 1 | Battery, percent |
| 3 | 1 | Events waiting for an EVENT_ACK |
| 4 | 4 | Lock number |
| 8 | 2 | Recording, 0 for none |
| 10 | 8 | Wall clock, milliseconds since 1970, UTC |
| 18 | 8 | Uptime, milliseconds |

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
- The Enso Day and the phone state are wiped. They do not come back with the unlock: send them again.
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
| 20 | 1 | Source: 0 button, 1 touch, 2 double tap (0.2) |
| 21 | 1 | Bit 0: late, it happened with no session open |
| 22 | 2 | MARK: recording, 0 for none. STRIKE_THAT: seconds to forget, 60 |
| 24 | 4 | MARK: number of the next audio frame when it happened |

The watch keeps up to 16 on flash, through restarts, until each is acknowledged. It sends the ones
that wait after the STATUS of every session. **Do the work first, then send EVENT_ACK.** An event may
come twice: go by its number. When there are too many, the oldest mark goes. A strike goes last.

- **MARK**: keep this moment.
- **STRIKE_THAT**: forget everything captured in the `seconds` before its wall clock time, on every
  device, wherever it was recorded. It may arrive hours later. It still means that minute.
- **THE_ASK_STOP**: stop the answer now. It is only sent with a session open. On the `alo` watchface
  a tap means this, and not a recording, while bit 2 of PHONE_STATE is set: clear it when done.

### HAPTIC_ALERT

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | Reserved, `0` |
| 1 | 1 | Number of durations, 1 to 10 |
| 2 | 2 each | Milliseconds, 1 to 1000. They alternate on and off, starting with on |

5 seconds at most in all. A double buzz is `29 00 03 50 00 3C 00 50 00`.

### UNPAIR

From the app: the watch answers, then erases the key, its events and the Enso Day. While it is
locked it refuses, with result 3: unlock first. From the watch:
the wearer chose Forget alo. Delete the key on every device. The bond of the link stays, as the
Pebble app uses it.

## 7. Recording

**There is no command that starts a recording.** Only the wearer can, on the watch, right after
touching it or pressing a button. The app can only stop it.

The microphone starts once a frame with the red REC bar has reached the display, and the bar is over
everything until it stops, notifications included. A recording goes on under a notification. A phone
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

| Reason | Meaning | Do |
| --- | --- | --- |
| 1 | Stopped on the watch | Keep it |
| 2 | RECORD_STOP | Keep it |
| 3 | Privacy Lock | **Discard it** |
| 4 | Ghost Mode | Keep what came before |
| 5 | The session ended. The message rarely arrives | Keep it |
| 6 | A call, dictation, or a microphone that failed | Keep it |

Audio packets, sealed, on the Audio characteristic:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 2 | Recording |
| 2 | 4 | Number of the first frame in it, from 0 |
| 6 | 1 | Frames in it: 3, fewer in the last packet |
| 7 | | Each frame: length, 1; Speex data |

Decode each frame with one Speex wideband decoder (mono, 16-bit) kept for the whole recording. Frame
n starts n × 20 ms after the wall clock in RECORD_STATE. When numbers are missing, the link was too
slow: fill the gap with the decoder's concealment, so that marks stay in place. Audio takes about 2
KB/s. The watch asks for a 15 ms connection interval while it records.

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

## 10. Reserved for 0.2

A 0.1 watch answers these with result 1. Do not use the numbers for anything else.

| Opcode | Name | Rule that is already fixed |
| --- | --- | --- |
| `30` | OFF_THE_RECORD | Palm on the screen: pause Ambient for 15 minutes. The watch shows "Paused" only after the phone confirmed it |
| `31` | FELT_ACK | The watch vibrated, and the wearer felt it |
| `32` | NIGHTSTAND | Never text while the lock is on, or its state is unknown |

A mark by double tap is source `2` of MARK, and needs no new message.

## 11. What this protects, and what it does not

- **A neighbour, or another app on the phone**, cannot read a frame, make one up, replay one, or
  start a session. What they can do is read Info, and see that frames pass and how long they are.
- **Someone in the middle of the pairing** has one chance in a million to show the same code. The
  wearer has to compare it: the code is the protection.
- **A lost watch** has no transcripts, names or audio on it. It has the watch key, in flash that is
  not encrypted. Unpair it, or pair again, and the key is worth nothing.
- **Old traffic is not safe from a stolen key.** Session keys come from the watch key and the two
  nonces, so who records the radio today and takes the key tomorrow can read it, if the link was not
  encrypted: with a Mac. On the iPhone, the encryption of the link is in the way.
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

A session, with the watch key `00 01 … 1F` and the same nonces:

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
