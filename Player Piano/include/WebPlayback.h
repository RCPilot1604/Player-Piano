#pragma once

#include <cstdint>

class Settings;

namespace webPlayback {
bool begin(bool actuatorsReady);
bool actuatorsIdle();
void discardCommands();
void poll(Settings &settings);
void finishFrame();
#ifdef PIANO_PLAYBACK_TRACE
void recordOutput(uint8_t note, uint8_t pwm, uint64_t deadlineMs);
#else
// Provides the same output hook in builds where playback tracing is compiled
// out.
inline void recordOutput(uint8_t, uint8_t, uint64_t) {}
#endif
}
