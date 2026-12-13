# Player Piano firmware and hardware

This repository contains the ESP32 firmware, PCB files, and mechanical models for a removable player piano. The ESP32 turns MIDI notes into timed PWM outputs. PCA9635 chips distribute those outputs over I²C to MOSFETs that switch the solenoids above the keys.

The V1 build used a BLE-MIDI player such as Synthesia and introduced local, per-key tuning. V2 moved the solenoid holders into stiffer 2040 extrusion and introduced shared browser controls. The V2 post describes an early experiment that sent notes as the server parsed them. The Wi-Fi firmware here buffers timestamped notes and schedules them against the ESP32 clock. See the [V1 build post](https://urbanmakerkraft.com/2024/08/10/player-piano-project-v1/), [V2 build post](https://urbanmakerkraft.com/2025/01/10/player-piano-project-v2/), and [companion server repository](https://github.com/RCPilot1604/Player-Piano-Server).

## Build and connect

Install PlatformIO and run commands from the inner [`Player Piano/`](Player%20Piano/) directory, which contains [`platformio.ini`](Player%20Piano/platformio.ini). All three environments use the Arduino framework on the ESP32.

| Environment | Input and diagnostics |
| --- | --- |
| `esp32doit-devkit-v1` | BLE-MIDI, backed by a pinned Arduino-BLE-MIDI fork and NimBLE-Arduino. Connect to the advertised **Player Piano** MIDI device from a BLE-MIDI host. Serial monitor at 115200 baud. |
| `esp32doit-devkit-v1-websocket` | Wi-Fi client for the companion server’s Socket.IO device protocol v1. Serial monitor at 115200 baud. |
| `esp32doit-devkit-v1-websocket-trace` | Wi-Fi build with batch, scheduler, and PWM trace markers. Serial monitor at 460800 baud. |

```sh
cd "Player Piano"
pio run -e esp32doit-devkit-v1 -e esp32doit-devkit-v1-websocket -e esp32doit-devkit-v1-websocket-trace
pio run -e esp32doit-devkit-v1 -t upload
pio device monitor -e esp32doit-devkit-v1
```

Use the same environment for build, upload, and serial monitoring. For Wi-Fi, create the ignored `include/Passwords.h` with values for your network and backend. The host is a LAN hostname or IP address without a scheme. Use the backend’s Socket.IO port, which defaults to 1234. If the header is absent, the firmware builds and prints that Wi-Fi playback is disabled.

```cpp
#define PIANO_WIFI_SSID "your-network"
#define PIANO_WIFI_PASSWORD "" // Set locally if required.
#define PIANO_SERVER_HOST "192.0.2.10"
#define PIANO_SERVER_PORT 1234
```

## From MIDI to a key strike

```mermaid
flowchart LR
    BLE["BLE-MIDI callback"] --> S["ScheduleOn / ScheduleOff"]
    WiFi["Socket.IO network task"] --> I["FreeRTOS queue"]
    I --> B["PlaybackBuffer on Arduino loop"]
    B --> S
    S --> Q["Per-key PWM commands"]
    Q --> P["PCA9635 over I²C"]
    P --> K["MOSFET and solenoid"]
```

1. **Input and timing.** BLE receives Note On and Note Off on all MIDI channels. It assigns each event a local deadline 200 ms after arrival. Wi-Fi receives future score events and assigns deadlines from a local playback start time. The display’s `canSendBLE` flag gates remote scheduling in both builds while local calibration and test screens are active.
2. **Mechanical scheduling.** `ScheduleOn` and `ScheduleOff` look at a key’s current and last scheduled state. A repeat needs time for the key to strike and return. Given enough space, the scheduler can move a queued release to make room. For some short notes it substitutes a bounceback, a short strike that releases promptly. It can also discard or revise conflicting commands when the requested motion will not fit.
3. **PWM and calibration.** A `Note` expands a normal strike into a startup pulse, a velocity-dependent phase, and a hold until release. The velocity-dependent phase uses the per-key velocity bounds, configured PWM range, and volume scaler. A bounceback has its own 30 ms waveform and ends at zero PWM. The LCD and rotary encoder expose tuning and test strikes. NVS retains per-key velocity bounds and the adjustable PWM limits across restarts.
4. **Output and release.** The Arduino loop executes due `Commands` against the ESP32 clock, writes PWM, and updates key state. If a key is still held with no release scheduled after 10 seconds, the loop schedules an off command. Web playback also clears queued commands and releases active outputs when its session stops or fails.

## Wi-Fi session and clock

`WebPlayback` receives Socket.IO frames and parses JSON on a separate FreeRTOS task. It passes typed commands through a bounded queue. The Arduino loop owns the playback buffer, per-key commands, and PWM writes. Status and trace records travel back through queues for the network task to send or print.

The server invites registration with `pianoIdentify`. The device replies with `deviceHello {v: 1}` and waits for `deviceWelcome`. A song session runs through `pianoPrepare`, sequential `pianoBatch` messages, and `pianoArm`. Each batch holds up to 32 tuples of `[scoreUs, note, velocity]` and includes a `throughUs` watermark covering the score prefix already sent, including rests. Velocity zero means release.

The 1,024-event ring buffer requires 500 ms of score buffered before arming, or coverage to the end for shorter passages. Arming sets the local start 200 ms in the future. The deadline for an event is the local start plus its score timestamp minus the session’s score start position. The buffer dispatches events to the mechanical scheduler within the 200 ms lookahead, converting microsecond deadlines to the scheduler’s millisecond units. The device reports progress with `deviceStatus`.

A bad sequence or full queue, exhausted buffer, missed deadline, lost transport, or 1.5 s heartbeat timeout stops playback and releases active outputs. Pause uses `pianoStop`, and resume or a playing seek uses a new session ID. This checkout advertises song playback protocol v1. Browser free play requires a firmware build that explicitly advertises that capability.

## Hardware mapping

The design spans MIDI 21–108 (A0–C8). This checkout enables five PCA9635 boards in [`main.cpp`](Player%20Piano/src/main.cpp). The sixth range exists in [`Settings.h`](Player%20Piano/include/Settings.h) and is disabled in the default build.

| Board | I²C address | MIDI notes | Default |
| --- | --- | --- | --- |
| 1 | `0x40` | 21–36 | Enabled |
| 2 | `0x41` | 37–52 | Enabled |
| 3 | `0x42` | 53–68 | Enabled |
| 4 | `0x43` | 69–84 | Enabled |
| 5 | `0x44` | 85–100 | Enabled |
| 6 | `0x45` | 101–108 | Disabled |

Each board maps a note to `highest MIDI note on board - note`, so the highest note uses channel 0. The ESP32 uses GPIO 21 and 22 for SDA and SCL. At startup it configures the enabled PCA9635s for PWM, checks their I²C presence, and writes zero to their outputs before setting actuator power on GPIO 25 when all enabled boards respond.

## Where to read next

| Path | What it owns |
| --- | --- |
| [`src/main.cpp`](Player%20Piano/src/main.cpp) | Startup, BLE callbacks, scheduling decisions, Arduino loop, board definitions, and I²C output. |
| [`Note.cpp`](Player%20Piano/src/Note.cpp) and [`Commands.cpp`](Player%20Piano/src/Commands.cpp) | Per-key state and calibration, strike waveforms, and individual timestamped PWM writes. |
| [`Settings.h`](Player%20Piano/include/Settings.h) and [`Display.cpp`](Player%20Piano/src/Display.cpp) | Timing and hardware constants, local controls, and persistent tuning. |
| [`WebPlayback.cpp`](Player%20Piano/src/WebPlayback.cpp), [`PlaybackBuffer.h`](Player%20Piano/include/PlaybackBuffer.h), and [`PlaybackClock.h`](Player%20Piano/include/PlaybackClock.h) | Wi-Fi transport, session lifecycle, score buffering, and the monotonic local clock. |
| [`EAGLE/`](EAGLE/) and [`CAD/`](CAD/) | PCB design and fabrication files, plus Fusion and STEP models of the mechanism. |

## Verify changes

Build the three environments with the command above. The [native buffer test](Player%20Piano/test/web_playback_buffer.cpp) exercises batch order, deadline calculation, and fault handling without an ESP32. From the firmware directory, run it with a host C++ compiler, for example in a Visual Studio x64 Developer Command Prompt:

```cmd
cl /nologo /EHsc /std:c++17 /Iinclude /Fo"%TEMP%\piano-buffer.obj" /Fe"%TEMP%\piano-buffer.exe" test\web_playback_buffer.cpp
"%TEMP%\piano-buffer.exe"
```

The [MIDI generator](Player%20Piano/test/midi_generator.py) and [test score](Player%20Piano/test/test.mid) are manual playback fixtures. For a Wi-Fi timing check, use a disposable library, enable `PIANO_TRACE=1` on the server, and match batch sequence and session IDs against the trace firmware’s serial output. Check rapid repeats and release after pause or disconnect. A PWM trace records a software output attempt. Checking key travel and acoustic timing requires the physical mechanism.
