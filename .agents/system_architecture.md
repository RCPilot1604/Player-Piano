# Player Piano system architecture

Branch `codex/add-OTA`

The ESP32 receives scheduled MIDI events over Socket.IO. The browser provides tuning and test controls, and the firmware loads existing per-key velocity limits from NVS.

## Playback flow

1. The input handler passes Note On and Note Off to `ScheduleOn` and `ScheduleOff` in `main.cpp`. The scheduler checks the MIDI range and uses a `millis()` lookahead. It chooses ordinary strikes and releases, adjusts queued timing, substitutes a bounceback, or drops events based on the current and scheduled state of the note.
2. Each `Note` holds its own scheduled PWM steps. The Arduino loop scans those steps, sends due values to the selected PCA9635 board, updates logical key state, and removes executed steps. It also schedules a release for notes left on past the configured timeout.
3. The PCA9635 drives the MOSFET channels that switch the solenoids. The firmware requires PCA9635 library 0.6.2 or a compatible newer version and sets all channels to PWM mode. The ESP32 initializes and zeroes the enabled PWM boards before enabling actuator power when those boards report connected.

## Firmware modules

| Module | Responsibility |
| --- | --- |
| [`src/main.cpp`](../Player%20Piano/src/main.cpp) | Owns startup, the scheduling loop, I²C output, and power-enable GPIO. The actuator interlock checks playback and calibration activity before acquiring maintenance and holds GPIO 25 low during OTA. |
| `WebPlayback` | Uses Socket.IO and ArduinoJson on a separate FreeRTOS task. A bounded command queue feeds the playback loop, which owns the session and PWM state. On a score underrun the loop freezes its clock, releases held keys, and reports `rebuffering`. It arms the same session after receiving 500 ms of additional score coverage or coverage to the end. |
| [`Note`](../Player%20Piano/src/Note.cpp) | Holds the MIDI ID, per-key velocity limits, current and scheduled state, and a command vector. Maps incoming velocity through per-key bounds and the global volume scaler to PWM. Expands a strike into surge, velocity and hold phases, and a bounceback into a shorter sequence that ends in a release. |
| [`Commands`](../Player%20Piano/src/Commands.cpp) | Stores the PWM value and execution time of one actuator step. |
| [`Settings`](../Player%20Piano/include/Settings.h) | Holds the MIDI range, board address ranges, timing, PWM limits, runtime volume and PWM calibration, and solenoid enable state. The scheduling lookahead is 200 ms and the configured bounceback waveform is 30 ms. |
| [`platformio.ini`](../Player%20Piano/platformio.ini) | Configures the Arduino ESP32 toolchain and branch-specific libraries and upload settings. Public firmware headers are in [`include/`](../Player%20Piano/include/). |

## Free play

Free play is available on the WebSocket build and uses the same strike waveform as song playback. The server sends the global volume with each press. The firmware accepts free-play commands while its song buffer is idle, actuator power is enabled, and no calibration probe is active. Release clears that key's pending waveform and turns its output off. Song preparation, loss of actuator power or transport, queue overflow, and a 1.5 s heartbeat timeout clear held free-play keys. The existing per-note timeout also limits sustained output.

## Browser acoustic calibration

The WebSocket firmware advertises acoustic calibration capability during registration. The server may include a per-key acoustic profile in playback preparation. Manual bounds and a nine-point inverse loudness curve affect velocity mapping only during that WebSocket playback session. A mismatched PWM range bypasses the curve. The timing buffer and note scheduler retain their original responsibilities.

Calibration probes run only while song playback and free play are idle and actuator power is enabled. Free-play commands are ignored during a probe. Preparing a song ends any active probe and releases held free-play keys. Probes address only enabled board channels, use existing waveform limits, force release on completion, cancellation or transport loss, and enforce a cooldown between strikes. Normal probes exercise the STARTUP, VELOCITY and HOLD phases. Optional perturbations reduce one phase input at a time. Bounceback probes issue individual strikes or short pairs using the existing bounceback phase settings, and report the actual interval so the microphone can assess retriggering. The bench must confirm the relation between these observations and physical movement before changing scheduler timings.

## Hardware and test assets

- `Settings.h` maps MIDI notes 21–108 across six board ranges. The output channel is the board range’s upper note minus the incoming note number. Boards 1–5 are enabled at `0x40`–`0x44`, covering notes 21–100. Notes 101–108 are mapped to board 6 at `0x45`, which is disabled in this branch.
- [`EAGLE/`](../EAGLE/) contains PCB schematics, layouts, and fabrication exports for the ESP32 controller and solenoid drivers. [`CAD/`](../CAD/) contains the Fusion archive and STEP model for the mechanism. The EAGLE folder includes the `Board no 0R` variant.
- [`test/`](../Player%20Piano/test/) includes a Mido generator and a manual playback fixture for notes 21–100. Its bundled Python environment is host-side. [`lib/`](../Player%20Piano/lib/) contains PlatformIO’s library-directory README.

## Firmware environments and OTA

The WebSocket build uses device protocol v1. The trace build adds batch, scheduling, and output markers. The network task drains the bounded trace queue.

The USB-only provisioning environment seeds Wi-Fi settings, an HTTPS certificate and key, and an update token in the `piano-ota` NVS namespace. Release builds read that configuration at boot. Optional static IPv4 settings live in a separate NVS key so rollback images can still read the original Wi-Fi configuration. The existing calibration stays in `settings`.

The HTTPS listener on core 0 serves port 8443. It checks the update token, image family, size, and SHA-256. The core 1 actuator loop grants access to the inactive OTA partition only after the scheduler, free-play keys, calibration probe, and note queues are idle, GPIO 25 is low, and all enabled PWM channels have acknowledged zero. The Socket.IO task suspends the transport during maintenance and reconnects when playback is available.

A boot awaiting verification keeps actuator power low until the expected application fingerprint, Wi-Fi, HTTPS listener, and PWM initialization pass. A failed boot requests rollback. See [Direct-IP firmware updates](../OTA.md) for provisioning and verification.
