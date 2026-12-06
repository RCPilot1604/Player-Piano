#include "PlaybackBuffer.h"

#include <cassert>
#include <utility>
#include <vector>

using namespace webPlayback;

// Checks that a split chord waits for complete coverage and final-tick releases
// reach the scheduler before completion.
void chordAndFinalTick() {
  PlaybackBuffer buffer;
  std::vector<std::pair<Event, int64_t>> scheduled;
  auto schedule = [&](const Event &event, int64_t deadline) {
    scheduled.emplace_back(event, deadline);
  };
  assert(buffer.prepare(1, 0, 600000));
  const Event chord[] = {{0, 60, 80}, {0, 64, 80}, {0, 67, 80}};
  assert(buffer.append(1, 0, -1, chord, 3) == Result::Accepted);
  assert(buffer.nextBatchSequence() == 1 && buffer.bufferedThrough() == -1);
  assert(!buffer.arm(9000));
  const Event repeat[] = {{40000, 60, 0}, {80000, 60, 90}};
  assert(buffer.append(1, 1, 500000, repeat, 2) == Result::Accepted);
  assert(buffer.arm(10000));
  assert(buffer.dispatch(10000, schedule) == Result::Accepted);
  assert(scheduled.size() == 3);
  for (auto &entry : scheduled) assert(entry.second == 210000);
  assert(buffer.dispatch(90000, schedule) == Result::Accepted);
  assert(scheduled.size() == 5);
  assert(scheduled[3].first.velocity == 0 && scheduled[4].second == 290000);

  const Event final[] = {{600000, 60, 0}, {600000, 64, 0}, {600000, 67, 0}};
  assert(buffer.append(1, 2, 600000, final, 3) == Result::Accepted);
  assert(buffer.dispatch(610000, schedule) == Result::Accepted);
  assert(scheduled.size() == 8 && scheduled.back().second == 810000);
  assert(!buffer.atEnd(809999));
  assert(buffer.atEnd(810000));
  buffer.clear();
  assert(buffer.dispatch(900000, schedule) == Result::Ignored);
}

// Exercises duplicate and stale batches, underrun, and session ID reset on
// reconnect.
void staleSequenceAndInterruption() {
  PlaybackBuffer buffer;
  auto ignore = [](const Event &, int64_t) {};
  assert(buffer.prepare(1, 0, 1000000));
  const Event strike[] = {{0, 60, 80}};
  assert(buffer.append(1, 0, 500000, strike, 1) == Result::Accepted);
  assert(buffer.append(1, 0, 500000, strike, 1) == Result::Ignored);
  assert(buffer.append(1, 2, 850000, nullptr, 0) == Result::Fault);
  assert(buffer.arm(10000));
  assert(buffer.dispatch(10000, ignore) == Result::Accepted);
  assert(buffer.dispatch(710000, ignore) == Result::BufferExhausted);
  buffer.clear();
  assert(!buffer.prepare(1, 0, 1000000));
  assert(buffer.prepare(2, 750000, 1000000));
  assert(buffer.append(1, 1, 1000000, nullptr, 0) == Result::Ignored);
  assert(buffer.append(2, 0, 1000000, strike, 1) == Result::Fault);
  assert(buffer.append(2, 0, 1000000, nullptr, 0) == Result::Accepted);
  assert(buffer.arm(800000));
  assert(buffer.dispatch(1250000, ignore) == Result::Accepted);
  assert(buffer.atEnd(1250000));
  buffer.clear(true);
  assert(buffer.prepare(1, 0, 1000000));
}

// Verifies that a missed deadline faults before delivering the late event.
void lateEventIsNeverDispatched() {
  PlaybackBuffer buffer;
  assert(buffer.prepare(1, 0, 500000));
  const Event strike[] = {{0, 60, 80}};
  assert(buffer.append(1, 0, 500000, strike, 1) == Result::Accepted);
  assert(buffer.arm(0));
  assert(buffer.dispatch(200001, [](const Event &, int64_t) { assert(false); }) == Result::MissedDeadline);
}

// Runs the host-side playback buffer assertions without Arduino or PWM
// hardware.
int main() {
  chordAndFinalTick();
  staleSequenceAndInterruption();
  lateEventIsNeverDispatched();
}
