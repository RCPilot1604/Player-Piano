# Player Piano system architecture

Branch `branch-auto-calibration-fixed`

The ESP32 receives BLE-MIDI through the Arduino BLE-MIDI library’s NimBLE backend. The 16×2 LCD and rotary encoder provide local tuning and test controls.

## Playback flow

1. The input handler passes Note On and Note Off to `ScheduleOn` and `ScheduleOff` in `main.cpp`. The scheduler checks the MIDI range and uses a `millis()` lookahead. It chooses ordinary strikes and releases, adjusts queued timing, substitutes a bounceback, or drops events based on the current and scheduled state of the note.
2. Each `Note` holds its own scheduled PWM steps. The Arduino loop scans those steps, sends due values to the selected PCA9635 board, updates logical key state, and removes executed steps. It also schedules a release for notes left on past the configured timeout.
3. The PCA9635 drives the MOSFET channels that switch the solenoids. The firmware requires PCA9635 library 0.6.2 or a compatible newer version and sets all channels to PWM mode. The ESP32 initializes and zeroes the enabled PWM boards before enabling actuator power when those boards report connected.

## Firmware modules

| Module | Responsibility |
| --- | --- |
| [`src/main.cpp`](../Player%20Piano/src/main.cpp) | Owns startup, the input callbacks, scheduling decisions, the main loop, I²C output, and power-enable GPIO. Registers omnichannel BLE Note On and Note Off handlers and polls `MIDI.read()` in the Arduino loop. The connection LED reflects BLE status. The display’s `canSendBLE` flag gates scheduling. |
| `WebPlayback` | Uses Socket.IO and ArduinoJson on a separate FreeRTOS task. A bounded command queue feeds the playback loop, which owns the session and PWM state. |
| [`Note`](../Player%20Piano/src/Note.cpp) | Holds the MIDI ID, per-key velocity limits, current and scheduled state, and a command vector. Maps incoming velocity through per-key bounds and the global volume scaler to PWM. Expands a strike into surge, velocity and hold phases, and a bounceback into a shorter sequence that ends in a release. |
| [`Commands`](../Player%20Piano/src/Commands.cpp) | Stores the PWM value and execution time of one actuator step. |
| [`Settings`](../Player%20Piano/include/Settings.h) | Holds the MIDI range, board address ranges, timing, PWM limits, runtime volume and PWM calibration, and solenoid enable state. The scheduling lookahead is 200 ms and the configured bounceback waveform is 30 ms. |
| [`Display`](../Player%20Piano/src/Display.cpp) | Handles the 16×2 I²C LCD, encoder, and buttons. Provides volume, per-note velocity and PWM controls, and normal or bounceback test strikes. Initializes the note vector and calibration through ArduinoNvs and controls when incoming events may be scheduled. |
| [`platformio.ini`](../Player%20Piano/platformio.ini) | Configures the Arduino ESP32 toolchain and branch-specific libraries and upload settings. Public firmware headers are in [`include/`](../Player%20Piano/include/). |

## Free play

Free play is available on the WebSocket build and uses the same calibrated strike waveform as song playback. The server sends the global volume with each press. The firmware accepts free-play commands only while its song buffer is idle, actuator power is enabled, and the LCD permits remote playing. Release clears that key's pending waveform and turns its output off. Song preparation, local calibration, transport loss, queue overflow and a 1.5 s heartbeat timeout clear held free-play keys. The existing per-note timeout also limits sustained output.

On `branch-free-play`, `pio run -e esp32doit-devkit-v1 -e esp32doit-devkit-v1-websocket -e esp32doit-devkit-v1-websocket-trace` and the native `test/web_playback_buffer.cpp` test passed. Physical key movement and loudness still require a bench check.

## Browser acoustic calibration

The WebSocket firmware advertises acoustic calibration capability during registration. The server may include a per-key acoustic profile in playback preparation. Manual bounds and a nine-point inverse loudness curve affect velocity mapping only during that WebSocket playback session. A mismatched PWM range bypasses the curve. The timing buffer and note scheduler retain their original responsibilities.

Calibration probes run only while song playback and free play are idle, actuator power is enabled, and the LCD permits remote playback. Free-play commands are ignored during a probe. Preparing a song ends any active probe and releases held free-play keys. Probes address only enabled board channels, use existing waveform limits, force release on completion, cancellation or transport loss, and enforce a cooldown between strikes. Normal probes exercise the STARTUP, VELOCITY and HOLD phases. Optional perturbations reduce one phase input at a time. Bounceback probes issue individual strikes or short pairs using the existing bounceback phase settings, and report the actual interval so the microphone can assess retriggering. The bench must confirm the relation between these observations and physical movement before changing scheduler timings.

## Hardware and test assets

- `Settings.h` maps MIDI notes 21–108 across six board ranges. The output channel is the board range’s upper note minus the incoming note number. Boards 1–5 are enabled at `0x40`–`0x44`, covering notes 21–100. Notes 101–108 are mapped to board 6 at `0x45`, which is disabled in this branch.
- [`EAGLE/`](../EAGLE/) contains PCB schematics, layouts, and fabrication exports for the ESP32 controller and solenoid drivers. [`CAD/`](../CAD/) contains the Fusion archive and STEP model for the mechanism. The EAGLE folder includes the `Board no 0R` variant.
- [`test/`](../Player%20Piano/test/) includes a Mido generator and a manual playback fixture for notes 21–100. Its bundled Python environment is host-side. [`lib/`](../Player%20Piano/lib/) contains PlatformIO’s library-directory README.

## Playback environments

- `esp32doit-devkit-v1` builds BLE-MIDI with the fork pinned at `38393e1` and NimBLE-Arduino 2.6.0. BLE schedules from local arrival time, with received-note logging enabled as on the base branch.
- `esp32doit-devkit-v1-websocket` consumes version 1 of the device protocol in the server verification document. It supplies absolute local deadlines to the shared scheduler, flushes pending remote output on stop or transport loss, and uses the same PWM writes as BLE.
- `esp32doit-devkit-v1-websocket-trace` adds batch, scheduling, and output markers. The network task drains the bounded trace queue so PWM processing never waits for the serial port.

For a Wi-Fi bench build, put the following definitions in the ignored `Player Piano/include/Passwords.h`. Use the NestJS host's LAN address and Socket.IO port. A build without the header prints a message and leaves Wi-Fi playback disabled.

```cpp
#define PIANO_WIFI_SSID "test-network"
#define PIANO_WIFI_PASSWORD "" // Set locally if required.
#define PIANO_SERVER_HOST "192.0.2.10"
#define PIANO_SERVER_PORT 1234
```
