# Player Piano system architecture

Branch `branch-max22-ESP32-BLEMidi`

This headless branch swaps the receive library for `max22/ESP32-BLE-MIDI` and initializes all 88 notes from firmware defaults.

## Playback flow

1. The input handler passes Note On and Note Off to `ScheduleOn` and `ScheduleOff` in `main.cpp`. The scheduler checks the MIDI range and uses a `millis()` lookahead. It chooses ordinary strikes and releases, adjusts queued timing, substitutes a bounceback, or drops events based on the current and scheduled state of the note.
2. Each `Note` holds its own scheduled PWM steps. The Arduino loop scans those steps, sends due values to the selected PCA9635 board, updates logical key state, and removes executed steps. It also schedules a release for notes left on past the configured timeout.
3. The PCA9635 drives the MOSFET channels that switch the solenoids. The ESP32 initializes and zeroes the enabled PWM boards before enabling actuator power when those boards report connected.

## Firmware modules

| Module | Responsibility |
| --- | --- |
| [`src/main.cpp`](../Player%20Piano/src/main.cpp) | Owns startup, the input callbacks, scheduling decisions, the main loop, I²C output, and power-enable GPIO. Starts `BLEMidiServer` and registers connection, note, and control-change callbacks. Note callbacks accept the transport timestamp and schedule against local time. Control-change events are logged for diagnostics. |
| [`Note`](../Player%20Piano/src/Note.cpp) | Holds the MIDI ID, per-key velocity limits, current and scheduled state, and a command vector. Maps incoming velocity through per-key bounds and the global volume scaler to PWM. Expands a strike into surge, velocity and hold phases, and a bounceback into a shorter sequence that ends in a release. |
| [`Commands`](../Player%20Piano/src/Commands.cpp) | Stores the PWM value and execution time of one actuator step. |
| [`Settings`](../Player%20Piano/include/Settings.h) | Holds the MIDI and board ranges, 200 ms lookahead, 30 ms bounceback waveform, runtime volume, and solenoid enable state. The PWM getters return fixed firmware limits in this branch. |
| Display | `Display.h` and `Display.cpp` are absent. `initNotes()` fills the note vector with default velocity bounds, without an NVS calibration path. |
| [`platformio.ini`](../Player%20Piano/platformio.ini) | Configures the Arduino ESP32 toolchain and branch-specific libraries and upload settings. Public firmware headers are in [`include/`](../Player%20Piano/include/). |

## Hardware and test assets

- `Settings.h` maps MIDI notes 21–108 across six board ranges. The output channel is the board range’s upper note minus the incoming note number. Boards 1–6 are enabled at `0x40`–`0x45`, covering the full configured key range.
- [`EAGLE/`](../EAGLE/) contains PCB schematics, layouts, and fabrication exports for the ESP32 controller and solenoid drivers. The mechanical CAD exports live on `main` and `branch-sticky-key-debug`.
- [`test/`](../Player%20Piano/test/) includes a Mido generator and a manual playback fixture for notes 21–100. Its bundled Python environment is host-side. [`lib/`](../Player%20Piano/lib/) contains PlatformIO’s library-directory README.

## Branch-specific behavior

The library’s debugging is enabled. All six PCA boards are enabled, so startup checks the board at `0x45` as well as the other five.
