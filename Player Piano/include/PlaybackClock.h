#pragma once

#include <cstdint>
#include <esp_timer.h>

// Returns monotonic local time in milliseconds for the PWM scheduler, using the
// same underlying ESP32 clock as WebSocket playback.
inline uint64_t playbackMillis() {
  return esp_timer_get_time() / 1000;
}
