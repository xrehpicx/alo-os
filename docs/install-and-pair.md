# Install alo os and connect it to alo

`alo os` is PebbleOS with one thing added: your watch talks to the `alo` app by itself. Everything
your Pebble does today keeps working, and you can go back at any time.

**You do not need it to use `alo` with a Pebble.** With the PebbleOS that came on your watch, `alo`
works through the Pebble app. `alo os` adds touch on the watchface, one-tap recording with a red REC
bar, marks you can make away from your phone, recording and marking without a free hand, and a
Privacy Lock on your wrist.

It runs on **Pebble Round 2** and **Pebble Time 2**. This is an early version: put it on a watch you
can do without for an evening.

## Before you start

- The watch is paired with the Pebble app and connected.
- The battery is over 50%.
- The Pebble app is up to date.

## 1. Find your file

There are four files. Yours depends on when your watch was made, not on its color or strap.

| Watch | File |
| --- | --- |
| Pebble Round 2 | `normal_getafix_dvt2_….pbz` or `normal_getafix_dvt_….pbz` |
| Pebble Time 2 | `normal_obelix_pvt_….pbz` or `normal_obelix_pvt2_….pbz` |

Take the **first** one of your row. The Pebble app checks it against your watch before it sends
anything, and refuses the wrong one. It does not tell you so, though: in step 2, the screen says
**Idle** again right away instead of counting up. Then take the other file of your row. Nothing was
changed on the watch.

You do not have to care about slots. The watch has two places for its system and runs from one of
them. The file has both, and the app fills the one that is not in use.

:::{dropdown} Check first, with a computer
Turn on the Developer Connection in the Pebble app, and then:

```shell
python tools/alo/watch_info.py --phone 192.168.1.20
```

It only asks, and changes nothing. It prints the board, the slot the watch runs from, and the name
of your file.
:::

:::{dropdown} Pebble Time 2 made since December 2026
Some have a new display, board `pvt2`. The Pebble app does not know that board yet, and there is no
released PebbleOS for it to go back to. Do not install on one for now. `watch_info.py` tells you
which one you have.
:::

## 2. Put it on the watch

### With your iPhone

1. Save the file on the iPhone: download it, or AirDrop it from a Mac and choose **Files**.
2. In the Pebble app, open **Settings** and turn on **Show debug options**.
3. Also turn on **Disable FW update notifications**, which appears near it.
4. Go to **Devices**, tap **⋮** on your watch, then **Debug → Firmware Update Debug**.
5. Tap **Sideload FW** and choose the file.

The screen counts up to 100%. Keep the phone near the watch: it takes a few minutes, and the watch
restarts by itself. You see the PebbleOS logo with a small **alo os** under it, and then the menu, as
after any restart. Press **Back** for your watchface.
To check, open **Settings → System → Information** on the watch: there is a line **alo os** with the
version, the board and the slot.

### With a Mac

Use this only if the iPhone way does not work. The `pebble` tool installs what you tell it to,
without checking that it fits. So ask `watch_info.py` first, and copy the line it prints:

```shell
pebble fw install normal_getafix_dvt2_….pbz --slot 1 --phone 192.168.1.20
```

`--slot` is the one the watch is **not** running from.

### Go back to PebbleOS

On the same page of the Pebble app, tap **Update FW to …**. If it says **No FW available**, download
the PebbleOS file for your board from the
[PebbleOS releases](https://github.com/coredevices/PebbleOS/releases) and choose it with **Sideload
FW**. The watch restarts into recovery, and the app installs PebbleOS from there.

If the watch does not start: hold **Back + Up + Select** until the recovery screen shows, and open
the Pebble app. Recovery is a small system of its own. `alo os` never touches it.

## 3. Connect alo

Right after installing, the watch says once, for a few seconds: **Open alo on iPhone to connect**.
There is nothing to do on the watch.

1. On the iPhone, open `alo` → **Settings → Watch → Connect**. It finds the watch by itself.
2. The iPhone and the watch show the same six digits.
3. **Tap the watch**, or press Select. Done.

The watch says **Connected to alo** and goes back to the watchface.

If the numbers are not the same, press **Back** and start again.

### Your Mac and iPad

Nothing to do. They get the key of the watch from your iPhone. While the iPhone is near the watch,
they go through it. When it is away, they connect to the watch themselves after half a minute.

Always connect the watch from the **iPhone** first. Do not pair it in the Bluetooth settings of the
Mac: the watch only remembers one device there, and it would forget the iPhone.

## 4. Use it

Choose the **alo** watchface on the watch. Press a button to wake the screen, or tap it twice. Then:

| Do | What happens |
| --- | --- |
| Tap | Starts recording. Tap again to stop |
| Tap while `alo` is answering | Stops the answer |
| Swipe up | Marks this moment. Works away from the phone too |
| Swipe down | Forgets the last minute |

While it records there is a red **REC** bar at the top of the screen, whatever else is on it. It
cannot be hidden. Recording only starts on the watch, by you: nobody can start it from the phone.

Touches on a sleeping screen do nothing, so a sleeve cannot start a recording.

These work with **any** watchface:

| Do | What happens |
| --- | --- |
| Raise the watch to your mouth and hold it there | Starts recording. Lower your arm to send |
| Twist your wrist sharply, out and back | Throws away the recording you are making, or just made |
| Tap the glass twice, while Ambient or a meeting is on | Marks this moment. Works away from the phone too |
| Knock twice on the case (Pebble Time 2), at the same times | The same |
| Rest your palm on the screen for a second, then lift it | Off the record: pauses Ambient for 15 minutes |

You feel what happened: a **tick** is a mark, a **click** is a microphone that opens, a **thud** is one
that closes. No recording starts without its click, not even with vibrations turned off. Two ticks
mean that nothing was kept, or that it did not work. The watch only says **Paused** once your iPhone
paused as well.

With water on the glass, taps and palms are ignored for a few seconds.

### While Ambient is on

If you let `alo` use the watch's microphone for Ambient, there is a small **red dot** at the top of the
screen for as long as it may listen. It listens for a tenth of each second, and longer while someone
speaks. It stops by itself with the Privacy Lock, in Ghost Mode, when you take the watch off, when you
sleep, on the charger, and when Ambient ends.

The watch also tells `alo` what goes with the day: whether you walk or sit still, the song that plays,
that a call began, that you left notifications alone. Never from whom, or in which app, and never that
you slept. It does so **only** while Ambient is on. What happens while it is off, or while the watch is
locked, is gone.

### And by itself

- On the charger in the evening, it shows the time in a closed ring, with one line from `alo`.
- When you get up in the morning, it shows one line, once.
- It buzzes twice when you walk away from your phone.
- While you type, notifications are a faint tick. Calls and alarms are as always.
- The ring on the **alo** watchface is drawn by how you moved and how light it was. That part never
  leaves the watch.

To do it from any watchface, hold a button: **Settings → Quick Launch** has **alo Record**, **alo
Mark** and **alo Privacy Lock**.

In **Settings → alo** on the watch:

- **Privacy Lock** turns the microphone off for everything but phone calls, and empties the ring
  around the time. You can lock on the watch. To unlock, open `alo`.
- **Ghost Mode** stops recording and leaves the rest on.
- **Raise to Talk** is recording by raising your arm. Turn it off if it records when you drink.
- **Watchface Mic** lets other watchfaces use the microphone. It is off.
- **Forget alo** ends the connection for good.

## 5. The Pebble app next to alo

Keep it. Both use the same connection at the same time, and the Pebble app still does all it did:
notifications, the time, health, calls, music, and apps and watchfaces from the store.

**Updates.** With `alo os`, the Pebble app does not install updates by itself. It may still show that
a PebbleOS update is there. **Installing it replaces `alo os`** with the PebbleOS of the Pebble
people. That is safe, and the way back, but it is probably not what you want. For a new `alo os`, do
step 2 again with the new file.

## If something is wrong

| What you see | What to do |
| --- | --- |
| The app says **Idle** right after you chose the file | It is for the other board: take the other one of your row. Nothing was changed |
| "Failed to parse manifest" | The file is half of a pair, or damaged. Take the one without `slot` in its name |
| The watch is in recovery after installing | It could not start `alo os`. Open the Pebble app: it puts PebbleOS back. Then tell us |
| `alo` does not find the watch | Is it connected in the Pebble app? Then turn Bluetooth on the iPhone off and on |
| No code on the watch | Open **Settings → alo** on the watch and tap Connect again. After three refusals it stops asking |
| "Unlock in alo" | The Privacy Lock is on. Open `alo` on the iPhone |
| You lost the phone with `alo`, and the watch is locked | **Settings → System → Factory Reset** on the watch. It erases everything, lock and `alo os` too, and the Pebble app then installs PebbleOS |
