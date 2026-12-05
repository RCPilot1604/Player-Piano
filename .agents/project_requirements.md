# Player Piano engineering requirements

The system shall use a removable actuator assembly to play an 88-key acoustic piano from MIDI. V1 sets the playback baseline. V2 revises the mechanics and adds an experimental web control path.

| ID | Requirement | Verification |
| --- | --- | --- |
| HW-1 | Use one ESP32 controller and an addressable I²C chain of PCA9635 PWM boards. Provide 88 independently controlled MOSFET-driven solenoid channels across six boards, with flyback protection and separate 3.3 V logic and 24 V actuator power. Keep actuator power off during initialization until the controller and enabled PWM boards are ready. V1 used a cutoff MOSFET and the V2 design uses a relay to switch the actuator supply. | Check the schematic and channel map. Exercise every key and verify that startup leaves the actuators off until initialization completes. |
| HW-2 | Keep the assembly removable and align the actuators with the black and white keys. The V2 2040 extrusion and slide-in holders shall permit lateral adjustment while resisting lift and mount flex during chords. Plunger travel shall avoid the mechanical impacts that caused clicking in V1. | Check alignment across the keyboard, remove and reinstall the assembly, and observe mount movement and audible impacts during chord playback. |
| FW-1 | Accept BLE-MIDI Note On and Note Off events for MIDI notes 21–108. Convert velocity to calibrated actuator PWM so the keyboard can reproduce a range of dynamics with reasonably consistent loudness across keys. | Send a full-range note sweep, out-of-range events, and several velocities per key. |
| FW-2 | Schedule note events with enough time for the mechanism to strike and release. Use a short bounceback stroke where it fits, and suppress or revise conflicting events that would leave a key held or produce an impossible retrigger. | Play targeted MIDI fixtures for short notes, repeated notes, overlapping events, and redundant releases. |
| FW-3 | Provide LCD and rotary-encoder controls so the operator can adjust calibration without reflashing. Retain per-key calibration in nonvolatile storage across restarts. | Change a key’s limits, power-cycle, and verify the stored values and resulting strike. |
| WEB-1 | The V2 prototype shall provide shared, phone-friendly browser controls for song selection, play, pause, seek, and volume. Support adding songs and organizing or filtering them by category. The backend shall parse MIDI files and relay Note On and Note Off to the ESP32 over Socket.IO. | Exercise controls from two clients, check that both see shared playback state, and compare the backend’s event timing to actuator output on a reference track. |
| WEB-2 | The WebSocket firmware shall use the static Wi-Fi address `192.168.0.136/24` on the piano LAN. | Reboot the ESP32, check the IP in the serial log, and ping it from the LAN. |
| CAL-1 | Allow WebSocket playback to use server-managed per-key velocity bounds and a microphone-derived acoustic curve. | Verify manual bounds, sweep the enabled keys, and compare measured output across keys and volume settings. |
| CAL-2 | Characterize bounceback with controlled paired strikes and store a per-key repetition threshold. | Measure success and failure of the second strike independently at intervals around the reported threshold. |


The posts give no quantitative latency, jitter, or mechanical deflection limits. V2 reports inconsistent timing on the Socket.IO path and continued daily use of BLE-MIDI. The 88-channel target describes the design, while individual firmware branches may enable fewer boards.

Derived from the project write-ups. [V1 project post](https://urbanmakerkraft.com/2024/08/10/player-piano-project-v1/) · [V2 project post](https://urbanmakerkraft.com/2025/01/10/player-piano-project-v2/)
