#pragma once

namespace pianoOta {
// Load device configuration while actuator power is held off at startup.
void loadConfiguration();
bool configureWifiAddress();
const char *wifiSsid();
const char *wifiPassword();
const char *playbackHost();
unsigned playbackPort();

// Called from the Wi-Fi task. The HTTPS listener runs on its own core 0 task.
void networkConnected(bool connected);

// Called only on the actuator loop. Returns true when playback must be skipped.
bool poll(bool (*idle)(), bool (*prepare)(), bool (*restore)(), bool boardsReady);
bool blocksInput();
}
