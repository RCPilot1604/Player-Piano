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

// Carries a key event with an absolute score offset in microseconds. The buffer
// translates it to the local clock when dispatching.
struct Event {
  int64_t atUs;
  uint8_t note;
  uint8_t velocity;  // Zero means Note Off.
};

enum class State { Idle, Buffering, Armed, Playing, Rebuffering };
enum class Result { Accepted, Ignored, Fault, MissedDeadline };

// Bridges network batches and local playback deadlines. A fixed-size ring keeps
// memory bounded and lets the Arduino loop dispatch without doing network I/O.
class PlaybackBuffer {
public:
  // Starts buffering a newer session at the requested score position. Session
  // IDs reject late work from a stopped session.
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

  // Validates a sequenced batch before changing the ring. The through marker
  // certifies complete coverage up to that score time, even when the batch
  // contains no events.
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

  // Sets the first local deadline one lookahead ahead after enough score time
  // has buffered to start reliably.
  bool arm(int64_t now) {
    const int64_t needed = startPosition + prebufferUs;
    if ((state != State::Buffering && state != State::Rebuffering) ||
        throughUs < (needed < durationUs ? needed : durationUs)) return false;
    startClock = now + lookaheadUs;
    state = State::Armed;
    return true;
  }

  // Returns the sequence expected for the next new batch in this session.
  uint32_t nextBatchSequence() const { return nextSequence; }
  // Returns the score offset in microseconds through which the sender has
  // promised complete coverage.
  int64_t bufferedThrough() const { return throughUs; }

  // Returns the current score offset in microseconds, clamped to certified coverage.
  int64_t position(int64_t now) const {
    if (state != State::Playing || now < startClock) return startPosition;
    const int64_t time = startPosition + now - startClock;
    return time < throughUs ? time : throughUs;
  }

  // Freeze at the last certified score time once its events have been handed
  // off. Keep partial batches so recovery never replays already dispatched notes.
  bool pauseForRefill(int64_t now) {
    if (state != State::Playing || throughUs == durationUs ||
        (length && queue[head].atUs <= throughUs) ||
        now <= startClock + throughUs - startPosition) return false;
    startPosition = throughUs;
    state = State::Rebuffering;
    return true;
  }

  // Hands imminent events to the actuator scheduler with absolute local
  // deadlines in microseconds. Reports when an event is already late.
  template<class Schedule>
  Result dispatch(int64_t now, Schedule schedule) {
    if (state != State::Armed && state != State::Playing) return Result::Ignored;
    if (now >= startClock) state = State::Playing;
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

  // Checks that the full score has arrived, all events were handed off, and the
  // final score deadline has passed.
  bool atEnd(int64_t now) const {
    return state == State::Playing && throughUs == durationUs && !length &&
           now >= startClock + durationUs - startPosition;
  }

  // Discards the active session. Clear the session ID watermark only on
  // disconnect so the next server connection can start its own sequence.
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
