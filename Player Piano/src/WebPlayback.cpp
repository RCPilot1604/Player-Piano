#ifdef PIANO_WEBSOCKET
#include <Arduino.h>
#include <ArduinoJson.h>
#include <SocketIOclient.h>
#include <WiFi.h>
#include <atomic>
#include <bitset>
#include <cstring>

#include "PlaybackBuffer.h"
#include "Settings.h"
#include "WebPlayback.h"

#if __has_include("Passwords.h")
#include "Passwords.h"
#endif
#ifndef PIANO_WIFI_SSID
#define PIANO_WIFI_SSID ""
#endif
#ifndef PIANO_WIFI_PASSWORD
#define PIANO_WIFI_PASSWORD ""
#endif
#ifndef PIANO_SERVER_HOST
#define PIANO_SERVER_HOST ""
#endif
#ifndef PIANO_SERVER_PORT
#define PIANO_SERVER_PORT 1234
#endif

void ScheduleOn(uint8_t note, uint8_t velocity, uint64_t deadlineMs);
void ScheduleOff(uint8_t note, uint64_t deadlineMs);
void ReleasePlayback();
void PlayFreePlayKey(uint8_t id, bool pressed);

namespace webPlayback {
namespace {
// Identifies work the network task hands to the playback loop.
enum class CommandType { Prepare, Batch, Arm, Stop, Volume, Heartbeat };
enum class FreePlayCommand : uint8_t { None, Key, Stop, Heartbeat };
// Identifies playback status updates sent from the loop to the network task.
enum class NoticeType { Armed, Playing, Ended, Fault };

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
std::atomic<bool> disconnected{false};
std::atomic<bool> overflowed{false};
bool transportConnected = false;  // Used by the network task only.
bool welcomed = false;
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
  if (xQueueSend(notices, &notice, 0) != pdTRUE && type != NoticeType::Playing) {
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
  xQueueReset(commands);
  xQueueReset(notices);
  disconnected.store(true);
}

// Handles connection events and validates incoming Socket.IO payloads on the
// network task. Passes actuator commands to the loop through bounded queues.
void socketEvent(socketIOmessageType_t type, uint8_t *payload, size_t length) {
  if (type == sIOtype_DISCONNECT) {
    resetTransport();
    return;
  }
  if (type == sIOtype_CONNECT) {
    socket.send(sIOtype_CONNECT, "/");
    transportConnected = true;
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
  // Wait for the server's invitation after joining the Socket.IO namespace.
  if (strcmp(name, "pianoIdentify") == 0) {
    constexpr char hello[] = "[\"deviceHello\",{\"v\":1,\"freePlay\":true}]";
    socket.sendEvent(hello, sizeof(hello) - 1);
    return;
  }
  if (strcmp(name, "deviceWelcome") == 0) {
    welcomed = true;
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
  } else {
    return;
  }
  if (xQueueSend(commands, &command, 0) != pdTRUE) overflowed.store(true);
}

// Owns Wi-Fi, Socket.IO, and outgoing notices so network writes and trace
// logging stay off the actuator loop.
void networkTask(void *) {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(PIANO_WIFI_SSID, PIANO_WIFI_PASSWORD);
  socket.begin(PIANO_SERVER_HOST, PIANO_SERVER_PORT, "/socket.io/?EIO=4");
  socket.onEvent(socketEvent);
  bool wifiWasConnected = false;
  for (;;) {
    if (WiFi.status() == WL_CONNECTED) {
      if (!wifiWasConnected) {
        Serial.print("Piano Wi-Fi connected at ");
        Serial.println(WiFi.localIP());
        wifiWasConnected = true;
      }
#ifdef PIANO_PLAYBACK_TRACE
      const int64_t loopStarted = esp_timer_get_time();
#endif
      socket.loop();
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
        socket.sendEvent(encoded.c_str(), encoded.length());
#endif
      }
    } else {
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

// Ends the current playback session, reports a fault when supplied, and
// releases scheduled output. Transport loss also resets the session ID
// watermark.
void stop(int64_t now, const char *reason = nullptr, bool lost = false) {
  releaseFreePlay();
  if (buffer.state != State::Idle) {
    if (reason) report(NoticeType::Fault, now, reason);
    ReleasePlayback();
  }
  buffer.clear(lost);
}
}  // namespace

// Creates the transfer queues and starts the dedicated network task when Wi-Fi
// playback is configured.
bool begin() {
  if (!PIANO_WIFI_SSID[0] || !PIANO_SERVER_HOST[0]) {
    Serial.println("WebSocket disabled. Set PIANO_WIFI_SSID and PIANO_SERVER_HOST in Passwords.h.");
    return false;
  }
  commands = xQueueCreate(40, sizeof(Command));
  notices = xQueueCreate(12, sizeof(Notice));
#ifdef PIANO_PLAYBACK_TRACE
  traces = xQueueCreate(256, sizeof(Trace));
#endif
  if (commands && notices && xTaskCreatePinnedToCore(networkTask, "piano-socket", 8192, nullptr, 1, nullptr, 0) == pdPASS) {
    return true;
  }
  if (commands) vQueueDelete(commands);
  if (notices) vQueueDelete(notices);
#ifdef PIANO_PLAYBACK_TRACE
  if (traces) vQueueDelete(traces);
  traces = nullptr;
#endif
  commands = nullptr;
  notices = nullptr;
  Serial.println("Unable to start the WebSocket task.");
  return false;
}

// Drains queued song and free-play commands on the actuator loop and
// translates upcoming score events into local scheduler deadlines.
void poll(Settings &settings, bool canPlay) {
  if (!commands) return;
  int64_t now = esp_timer_get_time();
  if (disconnected.exchange(false)) stop(now, nullptr, true);
  if (overflowed.exchange(false)) {
    xQueueReset(commands);
    stop(now, "Piano inbound queue overflow or invalid packet");
  }
  if (!canPlay) stop(now, "Piano is in local calibration mode");
  const bool canFreePlay = canPlay && settings.getSolenoidState();
  if (!canFreePlay || now - lastFreePlayHeartbeat >= heartbeatTimeoutUs) releaseFreePlay();

  Command command;
  for (size_t i = 0; i < 8 && xQueueReceive(commands, &command, 0) == pdTRUE; ++i) {
    now = esp_timer_get_time();
    if (command.freePlay != FreePlayCommand::None) {
      if (!canFreePlay || buffer.state != State::Idle || command.id != 0) continue;
      lastFreePlayHeartbeat = now;
      if (command.freePlay == FreePlayCommand::Stop) {
        releaseFreePlay();
      } else if (command.freePlay == FreePlayCommand::Key) {
        const auto note = static_cast<uint8_t>(command.a);
        const bool pressed = command.b;
        if (freePlayKeys.test(note) == pressed) continue;
        if (pressed) settings.setVolumeScaler(command.volume);
        PlayFreePlayKey(note, pressed);
        freePlayKeys.set(note, pressed);
      }
    } else if (command.type == CommandType::Prepare) {
      const bool replacing = buffer.state != State::Idle;
      if (buffer.prepare(command.id, command.a, command.b)) {
        releaseFreePlay();
        if (replacing) ReleasePlayback();
        settings.setVolumeScaler(command.volume);
        muted = command.volume == 0;
        lastHeartbeat = now;
        if (!canPlay) stop(now, "Piano is in local calibration mode");
      }
    } else if (command.id == buffer.sessionId && buffer.state != State::Idle) {
      lastHeartbeat = now;
      switch (command.type) {
        case CommandType::Batch: {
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
          if (buffer.arm(now)) {
            report(NoticeType::Armed, now);
            lastReport = now;
          } else if (buffer.state == State::Buffering) {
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
          break;
      }
    }
  }

  now = esp_timer_get_time();
  if (buffer.state != State::Idle && now - lastHeartbeat >= heartbeatTimeoutUs) {
    stop(now, "Piano heartbeat timed out");
    return;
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
  if (dispatched == Result::BufferExhausted) {
    stop(now, "Piano playback buffer exhausted");
    return;
  }
  if (dispatched == Result::MissedDeadline) {
    stop(now, "Piano missed a note deadline");
    return;
  }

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
  // PWM commands use millisecond deadlines rounded up. Give the final tick that same deadline.
  if (now >= 1000 && buffer.atEnd(now - 1000)) {
    report(NoticeType::Ended, now);
    stop(now);
  }
}
}  // namespace webPlayback
#endif
