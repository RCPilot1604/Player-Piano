#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace webPlayback {
constexpr uint32_t protocolVersion = 1;
constexpr size_t batchSize = 32;
constexpr int64_t lookaheadUs = 200000;
constexpr int64_t prebufferUs = 500000;
constexpr int64_t maxDurationUs = 86400000000LL;

struct Event {
  int64_t atUs;
  uint8_t note;
  uint8_t velocity;  // Zero means Note Off.
};

enum class State { Idle, Buffering, Armed, Playing };
enum class Result { Accepted, Ignored, Fault, BufferExhausted, MissedDeadline };

class PlaybackBuffer {
public:
  bool prepare(uint32_t id, int64_t position, int64_t duration) {
    if (!id || id <= newestId) return false;
    if (position < 0 || duration < position || duration > maxDurationUs) return false;
    newestId = id;
    sessionId = id;
    startPosition = position;
    durationUs = duration;
    throughUs = position - 1;
    latestEvent = -1;
    nextSequence = 0;
    head = 0;
    length = 0;
    state = State::Buffering;
    return true;
  }

  Result append(uint32_t id, uint32_t sequence, int64_t through, const Event *events, size_t count) {
    if (id != sessionId || state == State::Idle || sequence < nextSequence) return Result::Ignored;
    if (sequence != nextSequence || count > batchSize || length + count > queue.size() ||
        through < throughUs || through > durationUs) return Result::Fault;
    int64_t last = latestEvent;
    for (size_t i = 0; i < count; ++i) {
      const Event &event = events[i];
      if (event.atUs < startPosition || event.atUs > durationUs || event.atUs <= throughUs ||
          event.atUs < last || event.note < 21 || event.note > 108 || event.velocity > 127) {
        return Result::Fault;
      }
      last = event.atUs;
    }
    for (size_t i = 0; i < count; ++i) queue[(head + length++) % queue.size()] = events[i];
    latestEvent = last;
    throughUs = through;
    ++nextSequence;
    return Result::Accepted;
  }

  bool arm(int64_t now) {
    const int64_t needed = startPosition + prebufferUs;
    if (state != State::Buffering || throughUs < (needed < durationUs ? needed : durationUs)) return false;
    startClock = now + lookaheadUs;
    state = State::Armed;
    return true;
  }

  uint32_t nextBatchSequence() const { return nextSequence; }
  int64_t bufferedThrough() const { return throughUs; }

  int64_t position(int64_t now) const {
    if (state != State::Playing || now < startClock) return startPosition;
    const int64_t time = startPosition + now - startClock;
    return time < durationUs ? time : durationUs;
  }

  template<class Schedule>
  Result dispatch(int64_t now, Schedule schedule) {
    if (state != State::Armed && state != State::Playing) return Result::Ignored;
    if (now >= startClock) state = State::Playing;
    if (throughUs < durationUs && startPosition + now - startClock >= throughUs) return Result::BufferExhausted;
    while (length && queue[head].atUs <= throughUs) {
      const Event &event = queue[head];
      const int64_t deadline = startClock + event.atUs - startPosition;
      if (deadline > now + lookaheadUs) break;
      if (deadline < now) return Result::MissedDeadline;
      schedule(event, deadline);
      head = (head + 1) % queue.size();
      --length;
    }
    return Result::Accepted;
  }

  bool atEnd(int64_t now) const {
    return state == State::Playing && throughUs == durationUs && !length &&
           now >= startClock + durationUs - startPosition;
  }

  void clear(bool disconnected = false) {
    state = State::Idle;
    sessionId = 0;
    length = 0;
    if (disconnected) newestId = 0;
  }

  uint32_t sessionId = 0;
  State state = State::Idle;

private:
  std::array<Event, 1024> queue{};
  size_t head = 0;
  size_t length = 0;
  uint32_t newestId = 0;
  uint32_t nextSequence = 0;
  int64_t startPosition = 0;
  int64_t startClock = 0;
  int64_t durationUs = 0;
  int64_t throughUs = -1;
  int64_t latestEvent = -1;
};
}  // namespace webPlayback
