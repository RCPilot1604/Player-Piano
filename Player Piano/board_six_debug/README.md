# BOARD_SIX standalone check

Run this on the populated ESP32 controller at COM16. BOARD_SIX has no ESP32;
its PCA9635 is address `0x45` on the controller's shared I2C bus. This sketch
does not use Wi-Fi, the playback server, or the browser.

From the inner `Player Piano` directory:

```powershell
pio run -d board_six_debug
pio run -d board_six_debug -t upload --upload-port COM16
python board_six_debug/observe.py
```

Close other serial monitors and camera apps first. The sketch configures and
clears all six PCA9635s before enabling the shared actuator supply on GPIO25.
It then pulses each `0x45` channel individually and prints `ON` and `OFF`
records at 115200 baud. Any I2C failure prints `FAIL` and turns the supply off.
Stop the repeating sweep by restoring the regular firmware or powering down.

`observe.py` records serial events and frames from the Logitech C930e. It saves
green-pixel measurements to `observations.csv`, serial events to `serial.log`,
and the brightest frame associated with each channel to `best_channel_XX.jpg`.
These generated files are ignored by Git.

## Observed on this controller

The `0x45` sweep completed repeatedly without a reported I2C error. The USB
camera showed bright green pulses during the LED8-LED15 half. In the captured
view, channels 0-7 stayed near the dark baseline (at most 317 detected bright
green pixels), while channels 9, 11, 14 and 15 produced frames with 3794, 1331,
1085 and 821 pixels respectively. Camera buffering means those frame labels
are approximate at the individual-channel level; the half-board distinction
is the useful finding. The camera sees only part of the board, so a dark frame
does not prove every unobserved indicator is disconnected.

The production BOARD_SIX mapping was changed from notes 101-108 -> channels
7-0 to notes 101-108 -> channels 15-8. The regular WebSocket firmware was
rebuilt, uploaded through COM16, and confirmed to boot and reconnect. Browser
free play was not used as evidence for this standalone hardware test.

The original error came from using `BOARD_6_MAX_ID` as the channel origin.
That works on boards 1-5 because each has 16 notes, but it maps the first note
of the eight-note BOARD_SIX to channel 7. Using the first note of its full
16-channel span maps 101 to 15 and 108 to 8, matching the other boards.
