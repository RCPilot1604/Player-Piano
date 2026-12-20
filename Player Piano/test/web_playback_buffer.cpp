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

// Exercises duplicate and stale batches and session ID reset on reconnect.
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

void resumesAfterUnderrun() {
  PlaybackBuffer buffer;
  std::vector<std::pair<Event, int64_t>> scheduled;
  auto schedule = [&](const Event &event, int64_t deadline) {
    scheduled.emplace_back(event, deadline);
  };
  assert(buffer.prepare(1, 100000, 1900000));
  const Event opening[] = {{100000, 64, 80}, {600000, 64, 0}};
  assert(buffer.append(1, 0, 600000, opening, 2) == Result::Accepted);
  assert(buffer.arm(0));
  assert(buffer.dispatch(0, schedule) == Result::Accepted);
  assert(buffer.dispatch(500000, schedule) == Result::Accepted);
  assert(!buffer.pauseForRefill(699999));
  assert(buffer.pauseForRefill(700001));
  assert(buffer.position(1000000) == 600000);
  assert(scheduled.size() == 2 && scheduled.back().second == 700000);

  const Event partialChord[] = {{620000, 60, 80}};
  assert(buffer.append(1, 1, 619999, partialChord, 1) == Result::Accepted);
  assert(!buffer.arm(1000000));
  assert(buffer.dispatch(1000000, schedule) == Result::Ignored);
  const Event restOfChord[] = {{620000, 67, 80}};
  assert(buffer.append(1, 2, 1099999, restOfChord, 1) == Result::Accepted);
  assert(!buffer.arm(1200000));
  assert(buffer.append(1, 3, 1100000, nullptr, 0) == Result::Accepted);
  assert(buffer.arm(1200000));
  assert(buffer.position(1300000) == 600000);
  assert(buffer.dispatch(1220000, schedule) == Result::Accepted);
  assert(scheduled.size() == 4);
  assert(scheduled[2].first.note == 60 && scheduled[3].first.note == 67);
  assert(scheduled[2].second == 1420000 && scheduled[3].second == 1420000);

  // An empty ring during a certified rest does not pause the score.
  assert(buffer.dispatch(1600000, schedule) == Result::Accepted);
  assert(!buffer.pauseForRefill(1600000));
  assert(buffer.position(1600000) == 800000);
  assert(buffer.pauseForRefill(1900001));
  assert(buffer.append(1, 4, 1900000, nullptr, 0) == Result::Accepted);
  assert(buffer.arm(2100000));
  assert(buffer.dispatch(3100000, schedule) == Result::Accepted);
  assert(buffer.atEnd(3100000));
  assert(scheduled.size() == 4);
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
  resumesAfterUnderrun();
  lateEventIsNeverDispatched();
}
