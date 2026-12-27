# alo os 0.2 on real hardware

**Nothing here was run on a watch yet.** 0.2 was built for the four boards, and tested on the emulator
and in unit tests. The emulator has no gestures on its glass, no motion, no voice and no clocks to
measure, so the tests play those. This page is the list to go through with a watch in hand.

## Not measured: power

No current was measured, and nothing below is a promise. Datasheets and one model from before the code
was written say what to expect; a Power Profiler Kit II has to say what it is.

| What | Expected, not measured | Check |
| --- | --- | --- |
| Gestures on the glass, felt states, nightstand | Next to nothing: the touch chip finds them by itself | Idle current next to 0.1 |
| Body state, raise, drop, flick | Next to nothing: the samples are taken for the health tracking already. After the wrist moved, the CPU wakes up 5 times a second for 3 seconds | Idle current while moving about |
| Double knock, Pebble Time 2 | More than the rest: the accelerometer goes from 25 to 208 Hz, in its lowest power mode, while Ambient, a meeting or a recording is on | Ambient on, with and without `CONFIG_SENSOR_IMU_LSM6DSO_DOUBLE_TAP` |
| Listening while Ambient is on | The model: 12 hours a day with 10% speech leave about 8.7 days on Pebble Time 2 and 3.8 on Pebble Round 2 | A quiet room, then a conversation |

What listening does about it, each limited to listening, so that recordings and dictation stay as they
were:

| Change | Where |
| --- | --- |
| Microphones at 0.8 MHz instead of 1.6 | `s_low_power_16k` in `drivers/audio/sf32lb52_pdm.c` |
| Deep WFI between periods, with HCLK at 48 MHz and `FORCE_HP` | `pbl_clk_sf32lb_deepwfi_audio_hold()` in `drivers/clk/sf32lb.c` |
| 100 ms of each second, 20 seconds of hold, bursts of six seconds over Bluetooth | `alo_sniff.c`, `alo_listen.c` |

The fourth is for every use of the microphone: 20 wakeups a second instead of 50
(`CONFIG_SERVICE_MIC_MANAGER_PERIOD_MS`). It adds 30 ms of delay to dictation.

## Not tried: does it work at all

Most likely to need work first:

1. **The microphone at 0.8 MHz.** The part on Pebble Round 2 is not public. If the dot is there and
   speech is never sent, turn `CONFIG_AUDIO_SF32LB52_PDM_LOW_POWER` off and compare.
2. **Deep WFI with the microphone on.** The register values are those of SiFli's own SDK. Listen for
   gaps and noise.
3. **Raise, drop and flick.** The angles and times in `alo_motion.c` are first guesses. Count false
   raises over a day with cups, phones and doors.
4. **Double knock.** ST recommends 417 Hz for it, and this uses 208. Shakes that wake the screen go
   through another filter while it is on: see that they still do.
5. **Tick, click and thud.** On Pebble Time 2 they are those Core Devices tuned. On Pebble Round 2 the
   lengths are computed, in `boards/getafix/Kconfig.defconfig`. On its `dvt` board the driver has no
   such effects, and plays pulses of 20, 40 and 80 ms.
6. **Palm.** That the chip reports one that lies still for a second, and when it lifts.
7. **Wet glass.** The jumps in `alo_guard.c` are made up. Hold it under a tap.
8. **Off the wrist.** That 75 seconds on a table are recognized, that a sleeping wrist is not, and that
   a resting wrist trembles more than `QUIET_VAR` on both sensors.
9. **In transit, typing, doorsteps.** A bus, a train, a desk that shakes. The light sensor of Pebble
   Round 2 is not calibrated for indoor light.
10. **Handshake of version 2.** Two X25519 multiplications on the Bluetooth task: how long they take.

With Pebble Time 2, the infrared sensor has the last word on whether it is worn, for 90 seconds after
it measured. Without a fresh measurement the watch counts as taken off until the arm moves.
