# Player Piano firmware and hardware

This repository contains the ESP32 firmware, PCB files, and mechanical models for a removable player piano. The ESP32 turns MIDI notes into timed PWM outputs. PCA9635 chips distribute those outputs over I²C to MOSFETs that switch the solenoids above the keys.

The V1 build used a BLE-MIDI player such as Synthesia and introduced local, per-key tuning. V2 moved the solenoid holders into stiffer 2040 extrusion and introduced shared browser controls. The V2 post describes an early experiment that sent notes as the server parsed them. The Wi-Fi firmware here buffers timestamped notes and schedules them against the ESP32 clock. See the [V1 build post](https://urbanmakerkraft.com/2024/08/10/player-piano-project-v1/), [V2 build post](https://urbanmakerkraft.com/2025/01/10/player-piano-project-v2/), and [companion server repository](https://github.com/RCPilot1604/Player-Piano-Server).

## Build and connect

Install PlatformIO and run commands from the inner [`Player Piano/`](Player%20Piano/) directory, which contains [`platformio.ini`](Player%20Piano/platformio.ini). All three environments use the Arduino framework on the ESP32.

| Environment | Input and diagnostics |
| --- | --- |
| `esp32doit-devkit-v1-websocket` | Normal release image. Serial monitor at 115200 baud. |
| `esp32doit-devkit-v1-websocket-trace` | Batch, scheduler, and PWM trace markers. Serial monitor at 460800 baud. |
| `esp32doit-devkit-v1-websocket-provision` | USB-only build that writes local network and HTTPS settings to NVS. |

```sh
cd "Player Piano"
pio run -e esp32doit-devkit-v1-websocket -e esp32doit-devkit-v1-websocket-trace
```

## Connect the ESP32

1. In the inner `Player Piano/` directory, copy
   [`include/Passwords.h.example`](Player%20Piano/include/Passwords.h.example)
   to `include/Passwords.h`.
2. Replace the Wi-Fi name and password placeholders. Set `PIANO_SERVER_HOST`
   to the NAS or Pi LAN IP, without `http://` or a port. Set
   `PIANO_SERVER_PORT` to the server's Socket.IO port. The server repo's
   Docker Compose setup uses `8080` by default, or the value of
   `PIANO_WEB_PORT` if you changed it.
3. Follow the [first installation over USB](OTA.md#first-installation-over-usb)
   to provision and upload the WebSocket firmware. Keep the filled-in header
   and generated OTA credentials local. Check the browser for a connected
   piano before playing.

If you use an HTTPS reverse proxy for browser access, keep the ESP32 connected
to the local HTTP endpoint. See [Direct-IP firmware updates](OTA.md) for
subsequent uploads and bench checks.

## From MIDI to a key strike

```mermaid
flowchart LR
    MIDI["MIDI file"] --> Server["Server parses and batches score events"]
    Server --> WiFi["ESP32 Socket.IO network task"]
    WiFi --> Queue["FreeRTOS command queue"]
    Queue --> Buffer["PlaybackBuffer on the Arduino loop"]
    Buffer --> Scheduler["ScheduleOn / ScheduleOff"]
    Scheduler --> Note["Note queues timed PWM steps"]
    Note --> PWM["PCA9635 over I²C"]
    PWM --> Key["MOSFET and solenoid"]
```

1. **Score events and timing.** The server parses the MIDI file and sends timestamped note events with the score position covered by each batch, including rests. The ESP32 buffers them on the Arduino loop and converts score timestamps to deadlines on its own clock. Velocity zero becomes a release. Muting suppresses new strikes and releases active outputs.
2. **Mechanical scheduling.** `ScheduleOn` and `ScheduleOff` use the key’s current and queued state. The scheduler can move a release to make room for a repeat, substitute a short self-releasing strike called a bounceback, or drop a conflicting event when the mechanism needs more time.
3. **Strike waveform.** A normal strike queues a startup pulse, a velocity-dependent phase, and a hold until release. For a key with a calibrated waveform in the current song session, the firmware uses per-key velocity limits and shared volume to interpolate PWM values and phase durations between the profile’s calibration points. A calibrated bounceback can use its own short waveform. Otherwise, the firmware uses its built-in waveforms, including a 30 ms bounceback. Velocity mapping can still use an acoustic profile supplied for that session or the per-key limits stored on the ESP32.
4. **Output and recovery.** The Arduino loop writes each due PWM value over I²C and updates the key state. It schedules a release after 10 seconds when a note is still scheduled on. If the score buffer runs out during playback, the firmware freezes at the last covered score position, clears pending strikes, and releases held keys. It resumes the same session after receiving another 500 ms of score coverage or enough coverage to reach the end. A stalled refill or lost connection stops playback and releases the outputs.

## Wi-Fi session and clock

`WebPlayback` receives Socket.IO frames and parses JSON on a separate FreeRTOS task. It passes typed commands through a bounded queue. The Arduino loop owns the playback buffer, per-key commands, and PWM writes. Status and trace records travel back through queues for the network task to send or print.

The server invites registration with `pianoIdentify`. The device replies with `deviceHello {v: 1}` and waits for `deviceWelcome`. A song session runs through `pianoPrepare`, sequential `pianoBatch` messages, and `pianoArm`. Each batch holds up to 32 tuples of `[scoreUs, note, velocity]` and includes a `throughUs` watermark covering the score prefix already sent, including rests. Velocity zero means release.

The 1,024-event ring buffer requires 500 ms of score buffered before arming, or coverage to the end for shorter passages. Arming sets the local start 200 ms in the future. The deadline for an event is the local start plus its score timestamp minus the session’s score start position. The buffer dispatches events to the mechanical scheduler within the 200 ms lookahead, converting microsecond deadlines to the scheduler’s millisecond units. The device reports progress with `deviceStatus`.

When confirmed score coverage runs out, the ESP32 freezes at the last covered position, releases held keys, and reports `rebuffering`. After another 500 ms of score arrives, or coverage reaches the end, the ESP32 arms a new local start for the same session. A prolonged refill stall, bad sequence, full queue, missed deadline, lost transport, or 1.5 s heartbeat timeout still stops playback and releases active outputs. Pause uses `pianoStop`, and resume or a playing seek uses a new session ID. This checkout advertises song playback protocol v1. Browser free play requires a firmware build that explicitly advertises that capability.

## Hardware mapping

The design spans MIDI 21–108 (A0–C8). All six PCA9635 boards are enabled in [`main.cpp`](Player%20Piano/src/main.cpp). The note ranges are defined in [`Settings.h`](Player%20Piano/include/Settings.h).

| Board | I²C address | MIDI notes | Default |
| --- | --- | --- | --- |
| 1 | `0x40` | 21–36 | Enabled |
| 2 | `0x41` | 37–52 | Enabled |
| 3 | `0x42` | 53–68 | Enabled |
| 4 | `0x43` | 69–84 | Enabled |
| 5 | `0x44` | 85–100 | Enabled |
| 6 | `0x45` | 101–108 | Enabled |

Boards 1–5 map their lowest note to channel 15 and their highest to channel 0. Board 6 uses channels 15–8 for notes 101–108. The ESP32 uses GPIO 21 and 22 for SDA and SCL. At startup it configures the enabled PCA9635s for PWM, checks their I²C presence, and writes zero to their outputs before setting actuator power on GPIO 25 when all enabled boards respond.

## Where to read next

| Path | What it owns |
| --- | --- |
| [`src/main.cpp`](Player%20Piano/src/main.cpp) | Startup, scheduling, the actuator interlock, and I²C output. |
| [`Note.cpp`](Player%20Piano/src/Note.cpp) and [`Commands.cpp`](Player%20Piano/src/Commands.cpp) | Per-key state and calibration, strike waveforms, and individual timestamped PWM writes. |
| [`Settings.h`](Player%20Piano/include/Settings.h) | Timing, hardware constants, and runtime playback settings. |
| [`WebPlayback.cpp`](Player%20Piano/src/WebPlayback.cpp), [`PlaybackBuffer.h`](Player%20Piano/include/PlaybackBuffer.h), and [`PlaybackClock.h`](Player%20Piano/include/PlaybackClock.h) | Wi-Fi transport, session lifecycle, score buffering, and the monotonic local clock. |
| [`EAGLE/`](EAGLE/) and [`CAD/`](CAD/) | PCB design and fabrication files, plus Fusion and STEP models of the mechanism. |

## Verify changes

Build the normal and trace environments with the command above. The [native buffer test](Player%20Piano/test/web_playback_buffer.cpp) exercises batch order, deadline calculation, and fault handling without an ESP32. From the firmware directory, run it with a host C++ compiler, for example in a Visual Studio x64 Developer Command Prompt:

```cmd
cl /nologo /EHsc /std:c++17 /Iinclude /Fo"%TEMP%\piano-buffer.obj" /Fe"%TEMP%\piano-buffer.exe" test\web_playback_buffer.cpp
"%TEMP%\piano-buffer.exe"
```

The [MIDI generator](Player%20Piano/test/midi_generator.py) and [test score](Player%20Piano/test/test.mid) are manual playback fixtures. For a Wi-Fi timing check, use a disposable library, enable `PIANO_TRACE=1` on the server, and match batch sequence and session IDs against the trace firmware’s serial output. Check rapid repeats and release after pause or disconnect. A PWM trace records a software output attempt. Checking key travel and acoustic timing requires the physical mechanism.
