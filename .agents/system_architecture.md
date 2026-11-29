# Player Piano system architecture

Branch `branch-websocket`

This experimental ESP32 firmware receives playback events over Wi-Fi and Socket.IO. The Angular client, NestJS backend, and MIDI-file parser are part of the separate [Player Piano Server repository](https://github.com/RCPilot1604/Player-Piano-Server).

## Playback flow

1. The input handler passes Note On and Note Off to `ScheduleOn` and `ScheduleOff` in `main.cpp`. The scheduler checks the MIDI range and uses a `millis()` lookahead. It chooses ordinary strikes and releases, adjusts queued timing, substitutes a bounceback, or drops events based on the current and scheduled state of the note.
2. Each `Note` holds its own scheduled PWM steps. The Arduino loop scans those steps, sends due values to the selected PCA9635 board, updates logical key state, and removes executed steps. It also schedules a release for notes left on past the configured timeout.
3. The PCA9635 drives the MOSFET channels that switch the solenoids. The ESP32 initializes and zeroes the enabled PWM boards before enabling actuator power when those boards report connected.

## Firmware modules

| Module | Responsibility |
| --- | --- |
| [`src/main.cpp`](../Player%20Piano/src/main.cpp) | Owns startup, the input callbacks, scheduling decisions, the main loop, I²C output, and power-enable GPIO. The Socket.IO client uses ArduinoJson to decode `midiEvent` note commands and feeds them into the note callbacks. The loop polls `webSocket.loop()`, and the display’s `canSendBLE` flag gates note scheduling even on this transport. |
| [`Note`](../Player%20Piano/src/Note.cpp) | Holds the MIDI ID, per-key velocity limits, current and scheduled state, and a command vector. Maps incoming velocity through per-key bounds and the global volume scaler to PWM. Expands a strike into surge, velocity and hold phases, and a bounceback into a shorter sequence that ends in a release. |
| [`Commands`](../Player%20Piano/src/Commands.cpp) | Stores the PWM value and execution time of one actuator step. |
| [`Settings`](../Player%20Piano/include/Settings.h) | Holds the MIDI and board ranges, 200 ms lookahead, 30 ms bounceback waveform, runtime calibration and volume, and solenoid enable state. |
| [`Display`](../Player%20Piano/src/Display.cpp) | Handles the 16×2 I²C LCD, encoder, and buttons. Provides volume, per-note velocity and PWM controls, and normal or bounceback test strikes. Initializes the note vector and calibration through ArduinoNvs and controls when incoming events may be scheduled. |
| [`platformio.ini`](../Player%20Piano/platformio.ini) | Configures the Arduino ESP32 toolchain and branch-specific libraries and upload settings. Public firmware headers are in [`include/`](../Player%20Piano/include/). |

## Hardware and test assets

- `Settings.h` maps MIDI notes 21–108 across six board ranges. The output channel is the board range’s upper note minus the incoming note number. Boards 1–5 are enabled at `0x40`–`0x44`, covering notes 21–100. Notes 101–108 are mapped to board 6 at `0x45`, which is disabled in this branch.
- [`EAGLE/`](../EAGLE/) contains PCB schematics, layouts, and fabrication exports for the ESP32 controller and solenoid drivers. The mechanical CAD exports live on `main` and `branch-sticky-key-debug`.
- [`test/`](../Player%20Piano/test/) includes a Mido generator and a manual playback fixture for notes 21–100. Its bundled Python environment is host-side. [`lib/`](../Player%20Piano/lib/) contains PlatformIO’s library-directory README.

## Branch-specific behavior

PlatformIO uses `[env:esp32dev]` with board `esp32doit-devkit-v1`. Building requires a local `include/Passwords.h`, which is ignored. `playUpdate` with `pause` writes zero PWM to the enabled boards and leaves the note queues and logical note state intact. `volumeUpdate` is logged without applying a remote volume change.
