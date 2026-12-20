#ifdef PIANO_WEBSOCKET
#include <Arduino.h>
#include <ArduinoJson.h>
#include <SocketIOclient.h>
#include <WiFi.h>
#include <atomic>
#include <bitset>
#include <cstring>

#include "PianoOta.h"
#include "PlaybackBuffer.h"
#include "Note.h"
#include "Settings.h"
#include "WebPlayback.h"

void ScheduleOn(uint8_t note, uint8_t velocity, uint64_t deadlineMs);
void ScheduleOff(uint8_t note, uint64_t deadlineMs);
void ReleasePlayback();
void PlayFreePlayKey(uint8_t id, bool pressed);
void writeNotePwm(uint8_t note, uint8_t pwm);
bool calibrationKeyEnabled(uint8_t note);
bool calibrationKeysIdle();
Note &calibrationKey(uint8_t note);

namespace webPlayback {
namespace {
// Identifies work the network task hands to the playback loop.
enum class CommandType { Prepare, Batch, Arm, Stop, Volume, Heartbeat, CalibrationInfo, Probe, WaveformProbe, BounceProbe, WaveformBounceProbe, CancelProbe };
enum class FreePlayCommand : uint8_t { None, Key, Stop, Heartbeat };
// Identifies playback status updates sent from the loop to the network task.
enum class NoticeType { Armed, Playing, Ended, Fault, Rebuffering };

// Carries one validated network command across the bounded queue to the
// playback loop. a and b carry timing values specific to the command type.
struct Command {
  CommandType type;
  FreePlayCommand freePlay;
  uint32_t id;
  uint32_t sequence;
  int64_t a;
  int64_t b;
  uint8_t volume;
  uint8_t count;
  Settings::WaveformPoint waveform;
  Event events[batchSize];
};

// Captures session progress and accepted batch coverage on the playback loop
// for socket reporting.
struct Notice {
  uint32_t id;
  NoticeType type;
  int64_t positionUs;
  int64_t throughUs;
  uint32_t nextSequence;
#ifdef PIANO_PLAYBACK_TRACE
  int64_t queuedAtUs;
#endif
  const char *reason;
};

// Adapts the Socket.IO client to send small outgoing events as a single
// WebSocket text frame.
class PianoSocket : public SocketIOclient {
public:
  // Prefixes the serialized event with the Engine.IO and Socket.IO packet types
  // and sends it as text. Returns false if the event exceeds the packet buffer.
  bool sendEvent(const char *payload, size_t length) {
    // WebSocketsClient can write the complete small frame in one TCP write.
    uint8_t packet[386] = {eIOtype_MESSAGE, sIOtype_EVENT};
    if (length > sizeof(packet) - 2) return false;
    std::memcpy(packet + 2, payload, length);
    return sendTXT(packet, length + 2);
  }
};

PianoSocket socket;
QueueHandle_t commands;
QueueHandle_t notices;
struct PendingProfile {
  uint32_t id;
  uint8_t format = 1;
  Settings::AcousticProfile profile;
  Settings::WaveformProfile waveform;
};

struct CalibrationNotice {
  uint32_t id;
  uint8_t note;
  const char *error;
  bool info;
  bool powered;
  uint8_t minPwm, maxPwm, minVelocity, maxVelocity;
  uint8_t count;
  uint8_t pwm[7];
  uint16_t duration[7];
  uint16_t elapsed[7];
  bool bounce;
  uint8_t secondPhase;
  uint16_t intervalMs;
  uint16_t minimumBounceMs;
};

QueueHandle_t profiles;
QueueHandle_t calibrationNotices;
PendingProfile activeProfile;
PendingProfile stagedProfile;
// Keep the legacy profile off the socket task's stack. A PendingProfile also
// contains the full waveform table, even when only the acoustic format is used.
PendingProfile legacyProfile;
size_t stagedBytes = 0;
uint32_t stagedCrc = 0;
uint32_t committedProfileId = 0;
size_t committedProfileBytes = 0;
CalibrationNotice probe;
CalibrationNotice lastProbeReply{};
bool lastProbeReplyValid = false;
int probePhase = -1;
int64_t probeAt = 0;
int64_t probeStartedAt = 0;
int64_t nextProbeAt = 0;
std::atomic<bool> disconnected{false};
std::atomic<bool> overflowed{false};
bool transportConnected = false;  // Used by the network task only.
bool welcomed = false;
bool helloPending = false;
uint32_t connectedAt = 0;
uint32_t lastServerEventAt = 0;
uint32_t helloSentAt = 0;
bool actuatorsReadyAtStartup = false;
PlaybackBuffer buffer;
bool muted = false;
std::bitset<128> freePlayKeys;
int64_t lastFreePlayHeartbeat = 0;
constexpr int64_t heartbeatTimeoutUs = 1500000;
#ifdef PIANO_PLAYBACK_TRACE
// Stores one timestamped diagnostic marker for the network task to print.
struct Trace {
  const char *kind;
  uint32_t id;
  uint32_t value;
  uint8_t note;
  int64_t scoreUs;
  int64_t deadlineUs;
  int64_t deviceUs;
};

QueueHandle_t traces;
std::atomic<uint32_t> lostTraces{0};

// Queues a timing marker without waiting for serial I/O. Counts markers lost
// when the trace queue fills.
void trace(const char *kind, uint32_t id, uint32_t value, uint8_t note = 0,
           int64_t scoreUs = -1, int64_t deadlineUs = -1) {
  if (!traces) return;
  const Trace entry{kind, id, value, note, scoreUs, deadlineUs, esp_timer_get_time()};
  if (xQueueSend(traces, &entry, 0) != pdTRUE) ++lostTraces;
}
#endif
int64_t lastHeartbeat = 0;
int64_t lastReport = 0;
constexpr int64_t refillTimeoutUs = 5000000;
int64_t refillStartedAt = 0;
bool releaseForRefill = false;

// Takes a scheduler-side status snapshot. Lifecycle notices can displace an
// older queued notice when the queue is full.
void report(NoticeType type, int64_t now, const char *reason = nullptr) {
  const Notice notice{buffer.sessionId, type, buffer.position(now), buffer.bufferedThrough(),
                      buffer.nextBatchSequence(),
#ifdef PIANO_PLAYBACK_TRACE
                      now,
#endif
                      reason};
  // Periodic progress may be dropped when the network task is busy.
  if (xQueueSend(notices, &notice, 0) != pdTRUE &&
      type != NoticeType::Playing && type != NoticeType::Rebuffering) {
    Notice discarded;
    xQueueReceive(notices, &discarded, 0);
    xQueueSend(notices, &notice, 0);
  }
}

// Clears connection-specific queues and signals the playback loop to release
// outputs on transport loss.
void resetTransport() {
  transportConnected = false;
  welcomed = false;
  helloPending = false;
  xQueueReset(commands);
  xQueueReset(notices);
  xQueueReset(profiles);
  xQueueReset(calibrationNotices);
  stagedProfile.id = 0;
  stagedBytes = 0;
  disconnected.store(true);
}

bool sendHello() {
  constexpr char readyHello[] = "[\"deviceHello\",{\"v\":1,\"freePlay\":true,\"acousticCalibration\":1,\"waveformCalibration\":2}]";
  constexpr char unavailableHello[] = "[\"deviceHello\",{\"v\":1,\"freePlay\":false,\"acousticCalibration\":1,\"waveformCalibration\":2}]";
  const char *hello = actuatorsReadyAtStartup ? readyHello : unavailableHello;
  if (!socket.sendEvent(hello, std::strlen(hello))) return false;
  helloPending = true;
  helloSentAt = millis();
  return true;
}

int hexDigit(char digit) {
  if (digit >= '0' && digit <= '9') return digit - '0';
  if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
  return -1;
}

bool decodeProfile(const char *encoded, PendingProfile &pending) {
  pending.format = 1;
  auto &profile = pending.profile;
  static_assert(sizeof(profile) == 2 + 88 * (2 + Settings::acousticKnots), "Unexpected profile layout");
  if (!encoded || strlen(encoded) != 2 * sizeof(profile)) return false;
  auto *bytes = reinterpret_cast<unsigned char *>(&profile);
  for (size_t i = 0; i < sizeof(profile); ++i) {
    const int high = hexDigit(encoded[i * 2]);
    const int low = hexDigit(encoded[i * 2 + 1]);
    if (high < 0 || low < 0) return false;
    bytes[i] = high * 16 + low;
  }
  for (const auto &key : profile.keys) {
    if (key.curve[0] == 255) continue;
    const bool manual = key.min <= key.max && key.max <= 127;
    uint8_t previous = manual ? key.min : 0;
    const uint8_t maximum = manual ? key.max : 127;
    for (uint8_t velocity : key.curve) {
      if (velocity < previous || velocity > maximum) return false;
      previous = velocity;
    }
  }
  return true;
}

// Profile v2 is transferred in small ordered chunks so no Socket.IO frame
// approaches the ArduinoJson receive limit. Only a complete validated image
// may enter the scheduler's profile queue.
void profileReply(uint32_t id, size_t next, bool ready = false, const char *error = nullptr) {
  char payload[180];
  if (error) snprintf(payload, sizeof(payload),
    "[\"deviceProfile\",{\"v\":1,\"id\":%lu,\"error\":\"%s\"}]",
    static_cast<unsigned long>(id), error);
  else snprintf(payload, sizeof(payload),
    "[\"deviceProfile\",{\"v\":1,\"id\":%lu,\"next\":%u,\"ready\":%s}]",
    static_cast<unsigned long>(id), static_cast<unsigned>(next), ready ? "true" : "false");
  socket.sendEvent(payload, strlen(payload));
}

bool validWaveform(const Settings::WaveformProfile &profile) {
  static_assert(sizeof(Settings::WaveformProfile) == 3 + 88 * (3 + 9 * 5 + 1 + 5), "Unexpected waveform layout");
  if (profile.format != 2 || profile.minPwm != 0 || profile.maxPwm != 140) return false;
  for (const auto &key : profile.keys) {
    if (key.active > 1 || key.bounceActive > 1) return false;
    if (!((key.min == 255 && key.max == 255) ||
          (key.min <= key.max && key.max <= 127))) return false;
    if (key.active) {
      for (const auto &point : key.points) {
        if (point.surgeMs < 1 || point.surgeMs > 10 || point.velocityPwm > 140 ||
            point.velocityMs < 1 || point.velocityMs > 50 ||
            point.holdPwm > 127 || point.surgeMs + point.velocityMs > 60) return false;
      }
    }
    if (key.bounceActive) {
      const auto &bounce = key.bounce;
      if (bounce.surgeMs < 1 || bounce.surgeMs > 20 || bounce.velocityPwm > 140 ||
          bounce.velocityMs < 1 || bounce.velocityMs > 10 ||
          bounce.surgeMs + bounce.velocityMs > 30 || bounce.holdPwm != 0) return false;
    }
  }
  return true;
}

uint32_t waveformCrc(const uint8_t *bytes, size_t count) {
  uint32_t crc = 0xffffffff;
  for (size_t index = 0; index < count; ++index) {
    crc ^= bytes[index];
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ (crc & 1 ? 0xedb88320UL : 0);
  }
  return ~crc;
}

// Handles connection events and validates incoming Socket.IO payloads on the
// network task. Passes actuator commands to the loop through bounded queues.
void socketEvent(socketIOmessageType_t type, uint8_t *payload, size_t length) {
  if (type == sIOtype_DISCONNECT) {
    Serial.println("Piano playback socket disconnected.");
    resetTransport();
    return;
  }
  if (type == sIOtype_CONNECT) {
    socket.send(sIOtype_CONNECT, "/");
    transportConnected = true;
    connectedAt = millis();
    lastServerEventAt = connectedAt;
    helloPending = false;
    return;
  }
  if (type != sIOtype_EVENT) return;

  DynamicJsonDocument document(4096);
  if (deserializeJson(document, payload, length)) {
    overflowed.store(true);
    return;
  }
  const char *name = document[0] | "";
  const JsonObjectConst data = document[1].as<JsonObjectConst>();
  if (data["v"] != protocolVersion) return;
  lastServerEventAt = millis();
  // Wait for the server's invitation after joining the Socket.IO namespace.
  if (strcmp(name, "pianoIdentify") == 0) {
    sendHello();
    return;
  }
  if (strcmp(name, "deviceWelcome") == 0) {
    welcomed = true;
    helloPending = false;
    Serial.println("Piano playback server connected.");
    return;
  }
#ifdef PIANO_PLAYBACK_TRACE
  if (welcomed && strcmp(name, "pianoClockProbe") == 0 && data["serverUs"].is<int64_t>()) {
    const int64_t deviceUs = esp_timer_get_time();
    char reply[128];
    snprintf(reply, sizeof(reply), "[\"deviceClock\",{\"v\":1,\"serverUs\":%lld,\"deviceUs\":%lld}]",
             static_cast<long long>(data["serverUs"].as<int64_t>()), static_cast<long long>(deviceUs));
    socket.sendEvent(reply, std::strlen(reply));
    return;
  }
#endif
  if (!welcomed || !data["id"].is<uint32_t>()) return;

  if (strcmp(name, "pianoProfileBegin") == 0) {
    const uint32_t id = data["id"];
    if (!id || !data["bytes"].is<uint16_t>() ||
        data["bytes"].as<uint16_t>() != sizeof(Settings::WaveformProfile) ||
        !data["crc32"].is<uint32_t>()) {
      profileReply(id, 0, false, "Invalid profile size");
      return;
    }
    stagedProfile.id = id;
    stagedProfile.format = 2;
    stagedBytes = 0;
    stagedCrc = data["crc32"].as<uint32_t>();
    committedProfileId = 0;
    std::memset(&stagedProfile.waveform, 0, sizeof(stagedProfile.waveform));
    profileReply(id, 0);
    return;
  }
  if (strcmp(name, "pianoProfileChunk") == 0) {
    const uint32_t id = data["id"];
    const char *encoded = data["hex"] | "";
    const size_t count = strlen(encoded);
    if (id != stagedProfile.id || !id || !data["offset"].is<uint16_t>() ||
        !count || count > 384 || count % 2 ||
        data["offset"].as<uint16_t>() > stagedBytes ||
        data["offset"].as<uint16_t>() + count / 2 > sizeof(stagedProfile.waveform)) {
      profileReply(id, stagedBytes, false, "Invalid profile chunk");
      return;
    }
    const size_t offset = data["offset"].as<uint16_t>();
    auto *bytes = reinterpret_cast<uint8_t *>(&stagedProfile.waveform);
    for (size_t i = 0; i < count; i += 2) {
      const int high = hexDigit(encoded[i]);
      const int low = hexDigit(encoded[i + 1]);
      if (high < 0 || low < 0) {
        profileReply(id, stagedBytes, false, "Invalid profile hex");
        return;
      }
      const auto value = static_cast<uint8_t>(high * 16 + low);
      if (offset < stagedBytes) {
        if (offset + count / 2 > stagedBytes || bytes[offset + i / 2] != value) {
          profileReply(id, stagedBytes, false, "Invalid repeated profile chunk");
          return;
        }
      } else bytes[offset + i / 2] = value;
    }
    if (offset == stagedBytes) stagedBytes += count / 2;
    profileReply(id, offset + count / 2);
    return;
  }
  if (strcmp(name, "pianoProfileCommit") == 0) {
    const uint32_t id = data["id"];
    if (id && id == committedProfileId && id != stagedProfile.id) {
      profileReply(id, committedProfileBytes, true);
      return;
    }
    if (id != stagedProfile.id || !id || stagedBytes != sizeof(stagedProfile.waveform) ||
        waveformCrc(reinterpret_cast<const uint8_t *>(&stagedProfile.waveform), stagedBytes) != stagedCrc ||
        !validWaveform(stagedProfile.waveform) || xQueueOverwrite(profiles, &stagedProfile) != pdTRUE) {
      profileReply(id, stagedBytes, false, "Invalid waveform profile");
      return;
    }
    committedProfileId = id;
    committedProfileBytes = stagedBytes;
    stagedProfile.id = 0;
    profileReply(id, stagedBytes, true);
    return;
  }

  Command command{};
  command.id = data["id"];
  if (strcmp(name, "pianoFreePlayKey") == 0) {
    if (!data["note"].is<uint8_t>() || !data["pressed"].is<bool>()) return;
    const uint8_t note = data["note"];
    const bool pressed = data["pressed"];
    if (note < 21 || note > 108 ||
        (pressed && (!data["volume"].is<uint8_t>() || data["volume"].as<uint8_t>() > 100 ||
                     data["volume"].as<uint8_t>() == 0))) return;
    command.freePlay = FreePlayCommand::Key;
    command.a = note;
    command.b = pressed;
    if (pressed) command.volume = data["volume"];
  } else if (strcmp(name, "pianoFreePlayStop") == 0) {
    command.freePlay = FreePlayCommand::Stop;
  } else if (strcmp(name, "pianoFreePlayHeartbeat") == 0) {
    command.freePlay = FreePlayCommand::Heartbeat;
  } else if (strcmp(name, "pianoPrepare") == 0) {
    if (!data["positionUs"].is<int64_t>() || !data["durationUs"].is<int64_t>() ||
        !data["volume"].is<uint8_t>() || data["volume"].as<uint8_t>() > 100) {
      overflowed.store(true);
      return;
    }
    command.type = CommandType::Prepare;
    command.a = data["positionUs"];
    command.b = data["durationUs"];
    command.volume = data["volume"];
    if (data["waveformProfile"] == true) command.count = 2;
    if (data.containsKey("acousticProfile")) {
      legacyProfile.id = command.id;
      if (!decodeProfile(data["acousticProfile"].as<const char *>(), legacyProfile)) {
        overflowed.store(true);
        return;
      }
      xQueueOverwrite(profiles, &legacyProfile);
      command.count = 1;
    }
  } else if (strcmp(name, "pianoBatch") == 0) {
    command.type = CommandType::Batch;
    JsonArrayConst events = data["events"].as<JsonArrayConst>();
    if (events.isNull() || events.size() > batchSize || !data["sequence"].is<uint32_t>() ||
        !data["throughUs"].is<int64_t>()) {
      overflowed.store(true);
      return;
    }
    command.sequence = data["sequence"];
#ifdef PIANO_PLAYBACK_TRACE
    trace("batchReceipt", command.id, command.sequence);
#endif
    command.a = data["throughUs"];
    for (JsonArrayConst event : events) {
      if (event.size() != 3 || !event[0].is<int64_t>() || !event[1].is<uint8_t>() ||
          !event[2].is<uint8_t>()) {
        overflowed.store(true);
        return;
      }
      command.events[command.count++] = {event[0], event[1], event[2]};
    }
  } else if (strcmp(name, "pianoArm") == 0) {
    command.type = CommandType::Arm;
  } else if (strcmp(name, "pianoStop") == 0) {
    command.type = CommandType::Stop;
  } else if (strcmp(name, "pianoVolume") == 0) {
    if (!data["volume"].is<uint8_t>() || data["volume"].as<uint8_t>() > 100) return;
    command.type = CommandType::Volume;
    command.volume = data["volume"];
  } else if (strcmp(name, "pianoHeartbeat") == 0) {
    command.type = CommandType::Heartbeat;
  } else if (strcmp(name, "pianoCalibrationInfo") == 0) {
    command.type = CommandType::CalibrationInfo;
    command.a = data["note"] | 0;
  } else if (strcmp(name, "pianoCalibrationProbe") == 0) {
    if (!data["note"].is<uint8_t>() || !data["velocity"].is<uint8_t>() ||
        !data["variant"].is<uint8_t>()) return;
    command.type = CommandType::Probe;
    command.a = data["note"].as<uint8_t>();
    command.volume = data["velocity"];
    command.b = data["variant"].as<uint8_t>();
  } else if (strcmp(name, "pianoCalibrationWaveformProbe") == 0) {
    if (!data["note"].is<uint8_t>() || !data["velocity"].is<uint8_t>() ||
        !data["surgePwm"].is<uint8_t>() || !data["surgeMs"].is<uint8_t>() ||
        !data["velocityPwm"].is<uint8_t>() || !data["velocityMs"].is<uint8_t>() ||
        !data["holdPwm"].is<uint8_t>()) return;
    command.type = CommandType::WaveformProbe;
    command.a = data["note"].as<uint8_t>();
    command.volume = data["velocity"].as<uint8_t>();
    command.waveform = {data["surgePwm"].as<uint8_t>(), data["surgeMs"].as<uint8_t>(),
      data["velocityPwm"].as<uint8_t>(), data["velocityMs"].as<uint8_t>(),
      data["holdPwm"].as<uint8_t>()};
  } else if (strcmp(name, "pianoCalibrationBounce") == 0) {
    if (!data["note"].is<uint8_t>() || !data["velocity"].is<uint8_t>() ||
        !data["intervalMs"].is<uint16_t>()) return;
    command.type = CommandType::BounceProbe;
    command.a = data["note"].as<uint8_t>();
    command.volume = data["velocity"];
    command.b = data["intervalMs"].as<uint16_t>();
  } else if (strcmp(name, "pianoCalibrationWaveformBounce") == 0) {
    if (!data["note"].is<uint8_t>() || !data["velocity"].is<uint8_t>() ||
        !data["intervalMs"].is<uint16_t>() || !data["surgePwm"].is<uint8_t>() ||
        !data["surgeMs"].is<uint8_t>() || !data["velocityPwm"].is<uint8_t>() ||
        !data["velocityMs"].is<uint8_t>()) return;
    command.type = CommandType::WaveformBounceProbe;
    command.a = data["note"].as<uint8_t>();
    command.volume = data["velocity"].as<uint8_t>();
    command.b = data["intervalMs"].as<uint16_t>();
    command.waveform = {data["surgePwm"].as<uint8_t>(), data["surgeMs"].as<uint8_t>(),
      data["velocityPwm"].as<uint8_t>(), data["velocityMs"].as<uint8_t>(), 0};
  } else if (strcmp(name, "pianoCalibrationCancel") == 0) {
    command.type = CommandType::CancelProbe;
  } else {
    return;
  }
  if (!pianoOta::blocksInput() && xQueueSend(commands, &command, 0) != pdTRUE) overflowed.store(true);
}

void sendCalibrationNotice(const CalibrationNotice &notice) {
  StaticJsonDocument<768> json;
  JsonArray event = json.to<JsonArray>();
  event.add("deviceCalibration");
  JsonObject data = event.createNestedObject();
  data["v"] = protocolVersion;
  data["id"] = notice.id;
  if (notice.error) {
    data["error"] = notice.error;
  } else if (notice.info) {
    char enabled[89];
    for (uint8_t note = 21; note <= 108; ++note)
      enabled[note - 21] = calibrationKeyEnabled(note) ? '1' : '0';
    enabled[88] = '\0';
    data["enabled"] = static_cast<const char *>(enabled);
    data["powered"] = notice.powered;
    data["minPwm"] = notice.minPwm;
    data["maxPwm"] = notice.maxPwm;
    data["note"] = notice.note;
    data["minVelocity"] = notice.minVelocity;
    data["maxVelocity"] = notice.maxVelocity;
    data["minimumBounceMs"] = notice.minimumBounceMs;
    String encoded;
    serializeJson(json, encoded);
    socket.sendEvent(encoded.c_str(), encoded.length());
    return;
  } else {
    data["minPwm"] = notice.minPwm;
    data["maxPwm"] = notice.maxPwm;
    if (notice.bounce) data["intervalMs"] = notice.intervalMs;
    JsonArray phases = data.createNestedArray("phases");
    for (int i = 0; i < notice.count; ++i) {
      JsonArray phase = phases.createNestedArray();
      phase.add(notice.pwm[i]);
      phase.add(notice.duration[i]);
      phase.add(notice.elapsed[i]);
    }
  }
  String encoded;
  serializeJson(json, encoded);
  socket.sendEvent(encoded.c_str(), encoded.length());
}

// Owns Wi-Fi, Socket.IO, and outgoing notices so network writes and trace
// logging stay off the actuator loop.
void networkTask(void *) {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  if (!pianoOta::configureWifiAddress()) {
    Serial.println("Unable to configure the provisioned static IPv4 address.");
    vTaskDelete(nullptr);
    return;
  }
  WiFi.begin(pianoOta::wifiSsid(), pianoOta::wifiPassword());
  const char *host = pianoOta::playbackHost();
  if (host[0]) {
    socket.begin(host, pianoOta::playbackPort(),
                 "/socket.io/?EIO=4");
    socket.onEvent(socketEvent);
  }
  bool wifiWasConnected = false;
  bool playbackSuspended = false;
  for (;;) {
    if (WiFi.status() == WL_CONNECTED) {
      if (!wifiWasConnected) {
        Serial.print("Piano Wi-Fi connected at ");
        Serial.println(WiFi.localIP());
        wifiWasConnected = true;
        pianoOta::networkConnected(true);
      }
      if (!host[0] || pianoOta::blocksInput()) {
        if (transportConnected) {
          socket.disconnect();
          resetTransport();
          playbackSuspended = true;
        }
        vTaskDelay(1);
        continue;
      }
      if (playbackSuspended) {
        socket.begin(host, pianoOta::playbackPort(),
                     "/socket.io/?EIO=4");
        playbackSuspended = false;
      }
#ifdef PIANO_PLAYBACK_TRACE
      const int64_t loopStarted = esp_timer_get_time();
#endif
      socket.loop();
      if (transportConnected) {
        const uint32_t nowMs = millis();
        // A TCP connection can survive after the Socket.IO device session is
        // lost. Re-identify during silence and reconnect if no welcome arrives.
        if (!socket.isConnected() || (helloPending && nowMs - helloSentAt > 5000)) {
          Serial.println("Piano playback handshake timed out; reconnecting.");
          socket.disconnect();
          resetTransport();
        } else if (!helloPending &&
                   (welcomed ? nowMs - lastServerEventAt > 15000
                             : nowMs - connectedAt > 1500) &&
                   !sendHello()) {
          Serial.println("Piano playback hello failed; reconnecting.");
          socket.disconnect();
          resetTransport();
        }
      }
#ifdef PIANO_PLAYBACK_TRACE
      if (esp_timer_get_time() - loopStarted > 15000) {
        trace("socketLoop", 0, 0, 0, -1, loopStarted);
      }
#endif
      Notice notice;
      while (welcomed && xQueueReceive(notices, &notice, 0) == pdTRUE) {
        StaticJsonDocument<384> json;
        JsonArray event = json.to<JsonArray>();
        event.add("deviceStatus");
        JsonObject data = event.createNestedObject();
        data["v"] = protocolVersion;
        data["id"] = notice.id;
        data["positionUs"] = notice.positionUs;
        data["receivedThroughUs"] = notice.throughUs;
        data["nextSequence"] = notice.nextSequence;
        switch (notice.type) {
          case NoticeType::Armed: data["state"] = "armed"; break;
          case NoticeType::Playing: data["state"] = "playing"; break;
          case NoticeType::Rebuffering: data["state"] = "rebuffering"; break;
          case NoticeType::Ended: data["state"] = "ended"; break;
          case NoticeType::Fault:
            data["state"] = "fault";
            data["reason"] = notice.reason;
            break;
        }
        String encoded;
        serializeJson(json, encoded);
#ifdef PIANO_PLAYBACK_TRACE
        trace("statusReady", notice.id, static_cast<uint32_t>(notice.type), 0,
              notice.positionUs, notice.queuedAtUs);
        const int64_t sendStarted = esp_timer_get_time();
        const bool sent = socket.sendEvent(encoded.c_str(), encoded.length());
        trace("statusSend", notice.id, static_cast<uint32_t>(notice.type), sent ? 1 : 0,
              notice.positionUs, sendStarted);
#else
        if (!socket.sendEvent(encoded.c_str(), encoded.length()))
          Serial.println("Piano playback status send failed.");
#endif
      }
      CalibrationNotice calibration;
      while (welcomed && xQueueReceive(calibrationNotices, &calibration, 0) == pdTRUE)
        sendCalibrationNotice(calibration);
    } else {
      if (wifiWasConnected) pianoOta::networkConnected(false);
      wifiWasConnected = false;
      if (transportConnected) {
        socket.disconnect();
        resetTransport();
      }
    }
#ifdef PIANO_PLAYBACK_TRACE
    Trace entry;
    // Keep serial work on the network task, with a bounded amount per iteration.
    for (size_t i = 0; traces && i < 8 && xQueueReceive(traces, &entry, 0) == pdTRUE; ++i) {
      Serial.printf("pianoTrace,%s,%u,%u,%u,%lld,%lld,%lld\n", entry.kind,
                    static_cast<unsigned>(entry.id), static_cast<unsigned>(entry.value),
                    static_cast<unsigned>(entry.note), static_cast<long long>(entry.scoreUs), static_cast<long long>(entry.deadlineUs),
                    static_cast<long long>(entry.deviceUs));
    }
    const uint32_t dropped = lostTraces.exchange(0);
    if (dropped) Serial.printf("pianoTrace,dropped,%u\n", static_cast<unsigned>(dropped));
#endif
    vTaskDelay(1);
  }
}

void releaseFreePlay() {
  if (!freePlayKeys.any()) return;
  for (size_t note = 0; note < freePlayKeys.size(); ++note) {
    if (freePlayKeys.test(note)) PlayFreePlayKey(note, false);
  }
  freePlayKeys.reset();
}

void finishProbe(const char *error = nullptr) {
  if (probePhase < 0) return;
  writeNotePwm(probe.note, 0);
  probePhase = -1;
  probe.error = error;
  lastProbeReply = probe;
  lastProbeReplyValid = true;
  xQueueSend(calibrationNotices, &probe, 0);
}

void pollProbe(int64_t now, bool ready) {
  if (probePhase < 0) return;
  const int64_t elapsedUs = now - probeAt;
  const int64_t expectedUs = probe.duration[probePhase] * 1000;
  if (!ready || elapsedUs > expectedUs + (probe.bounce ? 2000 : 10000)) {
    finishProbe("Calibration interrupted or missed a phase deadline");
  } else if (elapsedUs >= expectedUs) {
    probe.elapsed[probePhase++] = (elapsedUs + 500) / 1000;
    if (probePhase == probe.count) {
      finishProbe();
    } else {
      writeNotePwm(probe.note, probe.pwm[probePhase]);
      probeAt = esp_timer_get_time();
      if (probe.bounce && probePhase == probe.secondPhase)
        probe.intervalMs = (probeAt - probeStartedAt + 500) / 1000;
    }
  }
}

void appendPhase(CalibrationNotice &reply, uint8_t pwm, uint16_t duration) {
  reply.pwm[reply.count] = pwm;
  reply.duration[reply.count++] = duration;
}

void appendBounce(CalibrationNotice &reply, const Settings &settings, uint8_t pwm) {
  appendPhase(reply, settings.BB_ON_PWM, settings.BB_STARTUP_DURATION);
  appendPhase(reply, pwm, settings.BB_VELOCITY_DURATION);
  if (settings.BB_HOLD_DURATION) appendPhase(reply, settings.HOLD_PWM, settings.BB_HOLD_DURATION);
}

void calibrationCommand(const Command &command, Settings &settings, bool ready, int64_t now) {
  if (command.type != CommandType::CalibrationInfo) {
    // A repeated request ID asks for the result of the same strike. Never
    // energize the solenoid a second time because its reply was delayed.
    if (probePhase >= 0 && command.id == probe.id) return;
    if (lastProbeReplyValid && command.id == lastProbeReply.id) {
      xQueueSend(calibrationNotices, &lastProbeReply, 0);
      return;
    }
  }
  CalibrationNotice reply{};
  reply.id = command.id;
  reply.minPwm = settings.getMinDPWM();
  reply.maxPwm = settings.getMaxDPWM();
  if (command.type == CommandType::CalibrationInfo) {
    reply.info = true;
    reply.powered = ready;
    reply.minimumBounceMs = settings.BOUNCEBACK_DURATION + 3;
    if (command.a >= settings.MIN_NOTE_ID && command.a <= settings.MAX_NOTE_ID) {
      reply.note = command.a;
      auto &note = calibrationKey(reply.note);
      reply.minVelocity = note.getMinVel();
      reply.maxVelocity = note.getMaxVel();
    }
  } else if (!ready || probePhase >= 0 || now < nextProbeAt || !calibrationKeysIdle()) {
    reply.error = "Piano must be powered and idle";
  } else if (!calibrationKeyEnabled(command.a) || command.volume > 127 ||
             (command.type == CommandType::Probe && command.b > 6) ||
             (command.type == CommandType::BounceProbe && command.b != 0 &&
              (command.b < settings.BOUNCEBACK_DURATION + 3 || command.b > 250)) ||
              reply.minPwm > reply.maxPwm || reply.maxPwm > settings.MAX_PWM ||
              (command.type == CommandType::WaveformProbe &&
               (command.waveform.surgeMs < 1 || command.waveform.surgeMs > 10 ||
                command.waveform.velocityMs < 1 || command.waveform.velocityMs > 50 ||
                command.waveform.velocityPwm > settings.MAX_PWM ||
                command.waveform.holdPwm > settings.HOLD_PWM ||
                command.waveform.surgeMs + command.waveform.velocityMs > 60)) ||
              (command.type == CommandType::WaveformBounceProbe &&
               (command.waveform.surgeMs < 1 || command.waveform.surgeMs > 20 ||
                command.waveform.velocityMs < 1 || command.waveform.velocityMs > 10 ||
                command.waveform.velocityPwm > settings.MAX_PWM ||
                command.waveform.surgeMs + command.waveform.velocityMs > 30 ||
                (command.b != 0 && (command.b < command.waveform.surgeMs +
                  command.waveform.velocityMs + 3 || command.b > 250))))) {
    reply.error = "Unsupported key, velocity, variant, or PWM settings";
  } else {
    reply.note = command.a;
    auto &note = calibrationKey(reply.note);
    const uint8_t pwm = note.calculatePWM(command.volume);
    if (command.type == CommandType::BounceProbe) {
      reply.bounce = true;
      appendBounce(reply, settings, pwm);
      if (command.b) {
        appendPhase(reply, 0, command.b - settings.BOUNCEBACK_DURATION);
        reply.secondPhase = reply.count;
        appendBounce(reply, settings, pwm);
      }
    } else if (command.type == CommandType::WaveformBounceProbe) {
      const auto &wave = command.waveform;
      reply.bounce = true;
      appendPhase(reply, wave.surgePwm, wave.surgeMs);
      appendPhase(reply, wave.velocityPwm, wave.velocityMs);
      if (command.b) {
        appendPhase(reply, 0, command.b - wave.surgeMs - wave.velocityMs);
        reply.secondPhase = reply.count;
        appendPhase(reply, wave.surgePwm, wave.surgeMs);
        appendPhase(reply, wave.velocityPwm, wave.velocityMs);
      }
    } else if (command.type == CommandType::WaveformProbe) {
      const auto &wave = command.waveform;
      appendPhase(reply, wave.surgePwm, wave.surgeMs);
      appendPhase(reply, wave.velocityPwm, wave.velocityMs);
      appendPhase(reply, wave.holdPwm, 350 - wave.surgeMs - wave.velocityMs);
    } else {
      appendPhase(reply, settings.ON_PWM, settings.STARTUP_DURATION);
      appendPhase(reply, pwm, note.velocityDuration(command.volume));
      appendPhase(reply, settings.HOLD_PWM, 350 - reply.duration[0] - reply.duration[1]);
      // Optional characterization perturbations only decrease one phase's energy.
      if (command.b) {
        const int phase = (command.b - 1) / 2;
        if (command.b % 2) reply.pwm[phase] = reply.pwm[phase] * 9 / 10;
        else reply.duration[phase] = reply.duration[phase] * 9 / 10;
      }
    }
    probe = reply;
    probePhase = 0;
    nextProbeAt = now + 750000;
    writeNotePwm(probe.note, probe.pwm[0]);
    probeStartedAt = probeAt = esp_timer_get_time();
    return;
  }
  if (command.type != CommandType::CalibrationInfo) {
    lastProbeReply = reply;
    lastProbeReplyValid = true;
  }
  xQueueSend(calibrationNotices, &reply, 0);
}

// Ends the current playback session, reports a fault when supplied, and
// releases scheduled output. Transport loss also resets the session ID
// watermark.
void stop(int64_t now, const char *reason = nullptr, bool lost = false) {
  if (reason) Serial.printf("Piano playback stopped: %s\n", reason);
  releaseFreePlay();
  if (buffer.state != State::Idle) {
    if (reason) report(NoticeType::Fault, now, reason);
    ReleasePlayback();
  }
  buffer.clear(lost);
  releaseForRefill = false;
}

// Check against the old coverage before accepting a late batch, so notes in
// that batch are timed from the resumed clock rather than already overdue.
void pauseForRefill(int64_t now) {
  if (!buffer.pauseForRefill(now)) return;
  refillStartedAt = now;
  releaseForRefill = true;
  report(NoticeType::Rebuffering, now);
  lastReport = now;
}
}  // namespace

// Creates the transfer queues and starts the dedicated network task when Wi-Fi
// playback is configured.
bool begin(bool actuatorsReady) {
  actuatorsReadyAtStartup = actuatorsReady;
  if (!pianoOta::wifiSsid()[0]) {
    Serial.println("Wi-Fi disabled. Install the USB provisioning build to configure it.");
    return false;
  }
  commands = xQueueCreate(40, sizeof(Command));
  notices = xQueueCreate(12, sizeof(Notice));
  profiles = xQueueCreate(1, sizeof(PendingProfile));
  calibrationNotices = xQueueCreate(4, sizeof(CalibrationNotice));
#ifdef PIANO_PLAYBACK_TRACE
  traces = xQueueCreate(256, sizeof(Trace));
#endif
  if (commands && notices && profiles && calibrationNotices &&
      xTaskCreatePinnedToCore(networkTask, "piano-socket", 12288, nullptr, 1, nullptr, 0) == pdPASS) {
    return true;
  }
  if (commands) vQueueDelete(commands);
  if (notices) vQueueDelete(notices);
  if (profiles) vQueueDelete(profiles);
  if (calibrationNotices) vQueueDelete(calibrationNotices);
#ifdef PIANO_PLAYBACK_TRACE
  if (traces) vQueueDelete(traces);
  traces = nullptr;
#endif
  commands = nullptr;
  notices = nullptr;
  Serial.println("Unable to start the WebSocket task.");
  return false;
}

// These are called only by the actuator loop.
bool actuatorsIdle() {
  return buffer.state == State::Idle && freePlayKeys.none() && probePhase < 0 &&
         (!commands || uxQueueMessagesWaiting(commands) == 0);
}

void discardCommands() {
  if (commands) xQueueReset(commands);
  if (profiles) xQueueReset(profiles);
}

// Drains queued song, free-play, and calibration commands on the actuator
// loop and translates upcoming score events into local scheduler deadlines.
void poll(Settings &settings) {
  if (!commands) return;
  int64_t now = esp_timer_get_time();
  if (disconnected.exchange(false)) {
    finishProbe("Piano disconnected");
    lastProbeReplyValid = false;
    stop(now, nullptr, true);
  }
  if (overflowed.exchange(false)) {
    xQueueReset(commands);
    finishProbe("Calibration queue overflow");
    stop(now, "Piano inbound queue overflow or invalid packet");
  }
  const bool canFreePlay = settings.getSolenoidState();
  if (!canFreePlay || now - lastFreePlayHeartbeat >= heartbeatTimeoutUs) releaseFreePlay();
  if (buffer.state == State::Idle) { settings.acousticProfile = nullptr; settings.waveformProfile = nullptr; }
  const bool ready = canFreePlay && settings.getSolenoidLastState();
  pollProbe(now, ready);

  Command command;
  for (size_t i = 0; i < 8 && xQueueReceive(commands, &command, 0) == pdTRUE; ++i) {
    now = esp_timer_get_time();
    if (command.freePlay != FreePlayCommand::None) {
      if (!canFreePlay || buffer.state != State::Idle || probePhase >= 0 || command.id != 0) continue;
      lastFreePlayHeartbeat = now;
      if (command.freePlay == FreePlayCommand::Stop) {
        releaseFreePlay();
      } else if (command.freePlay == FreePlayCommand::Key) {
        const auto note = static_cast<uint8_t>(command.a);
        const bool pressed = command.b;
        if (freePlayKeys.test(note) == pressed) continue;
        if (pressed) {
          settings.acousticProfile = nullptr;
          settings.waveformProfile = nullptr;
          settings.setVolumeScaler(command.volume);
        }
        PlayFreePlayKey(note, pressed);
        freePlayKeys.set(note, pressed);
      }
    } else if (command.type == CommandType::CalibrationInfo || command.type == CommandType::Probe ||
        command.type == CommandType::WaveformProbe || command.type == CommandType::WaveformBounceProbe ||
        command.type == CommandType::BounceProbe) {
      calibrationCommand(command, settings, ready && buffer.state == State::Idle && freePlayKeys.none(), now);
    } else if (command.type == CommandType::CancelProbe) {
      if (probe.id == command.id) finishProbe("Calibration cancelled");
    } else if (command.type == CommandType::Prepare) {
      const bool replacing = buffer.state != State::Idle;
      if (buffer.prepare(command.id, command.a, command.b)) {
        finishProbe("Playback started");
        releaseFreePlay();
        if (replacing) ReleasePlayback();
        releaseForRefill = false;
        settings.acousticProfile = nullptr;
        settings.waveformProfile = nullptr;
        if (command.count && xQueuePeek(profiles, &activeProfile, 0) == pdTRUE &&
            activeProfile.id == command.id) {
          if (command.count == 1 && activeProfile.format == 1)
            settings.acousticProfile = &activeProfile.profile;
          if (command.count == 2 && activeProfile.format == 2)
            settings.waveformProfile = &activeProfile.waveform;
        }
        settings.setVolumeScaler(command.volume);
        muted = command.volume == 0;
        lastHeartbeat = now;
      }
    } else if (command.id == buffer.sessionId && buffer.state != State::Idle) {
      lastHeartbeat = now;
      switch (command.type) {
        case CommandType::Batch: {
          pauseForRefill(now);
          const Result accepted = buffer.append(command.id, command.sequence, command.a, command.events, command.count);
          if (accepted == Result::Fault) {
            stop(now, "Piano rejected a note batch");
          }
#ifdef PIANO_PLAYBACK_TRACE
          if (accepted == Result::Accepted) {
            trace("batchAccepted", command.id, command.sequence, 0, buffer.position(now), command.a);
          }
#endif
          break;
        }
        case CommandType::Arm:
          if (buffer.state != State::Buffering) break;
          if (buffer.arm(now)) {
            report(NoticeType::Armed, now);
            lastReport = now;
          } else {
            stop(now, "Piano prebuffer is incomplete");
          }
          break;
        case CommandType::Stop:
          stop(now);
          break;
        case CommandType::Volume:
          settings.setVolumeScaler(command.volume);
          muted = command.volume == 0;
          if (muted) ReleasePlayback();
          break;
        case CommandType::Heartbeat:
        case CommandType::Prepare:
        case CommandType::CalibrationInfo:
        case CommandType::Probe:
        case CommandType::WaveformProbe:
        case CommandType::WaveformBounceProbe:
        case CommandType::BounceProbe:
        case CommandType::CancelProbe:
          break;
      }
    }
  }

  if (buffer.state == State::Idle) { settings.acousticProfile = nullptr; settings.waveformProfile = nullptr; }
  now = esp_timer_get_time();
  if (buffer.state != State::Idle && now - lastHeartbeat >= heartbeatTimeoutUs) {
    stop(now, "Piano heartbeat timed out");
    return;
  }
  if (buffer.state == State::Rebuffering) {
    if (!releaseForRefill && buffer.arm(now)) {
      report(NoticeType::Armed, now);
      lastReport = now;
    } else if (now - refillStartedAt >= refillTimeoutUs) {
      stop(now, "Piano did not receive enough music to resume");
      return;
    } else if (now - lastReport >= 100000) {
      report(NoticeType::Rebuffering, now);
      lastReport = now;
    }
  }
  const State previousState = buffer.state;
  const Result dispatched = buffer.dispatch(now, [](const Event &event, int64_t deadline) {
#ifdef PIANO_PLAYBACK_TRACE
    trace("schedule", buffer.sessionId, event.velocity, event.note, event.atUs, deadline);
#endif
    const uint64_t deadlineMs = (deadline + 999) / 1000;
    if (!event.velocity) ScheduleOff(event.note, deadlineMs);
    else if (!muted) ScheduleOn(event.note, event.velocity, deadlineMs);
  });
  if (dispatched == Result::MissedDeadline) {
    stop(now, "Piano missed a note deadline");
    return;
  }

  pauseForRefill(now);
  if (buffer.state == State::Playing && (previousState != State::Playing || now - lastReport >= 100000)) {
    report(NoticeType::Playing, now);
    lastReport = now;
  }
}

#ifdef PIANO_PLAYBACK_TRACE
// Records the PWM write attempt alongside its deadline so trace analysis can
// measure local scheduling error.
void recordOutput(uint8_t note, uint8_t pwm, uint64_t deadlineMs) {
  trace("pwm", buffer.sessionId, pwm, note, -1, deadlineMs * 1000);
}
#endif

// Checks for score completion after the loop has written this frame's due PWM
// steps, then reports completion and releases the session.
void finishFrame() {
  const int64_t now = esp_timer_get_time();
  // Give PWM steps at the coverage boundary time to run before releasing held keys.
  if (releaseForRefill && now - refillStartedAt >= 1000) {
    ReleasePlayback();
    releaseForRefill = false;
  }
  // PWM commands use millisecond deadlines rounded up. Give the final tick that same deadline.
  if (now >= 1000 && buffer.atEnd(now - 1000)) {
    report(NoticeType::Ended, now);
    stop(now);
  }
}
}  // namespace webPlayback
#endif
