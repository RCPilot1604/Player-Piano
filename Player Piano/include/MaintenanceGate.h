#pragma once

#include <atomic>

class MaintenanceGate {
public:
  enum class State { Idle, Requested, Preparing, Granted, Recover, Rejected, Fault };

  State state() const { return state_.load(); }

  bool transition(State from, State to) {
    return state_.compare_exchange_strong(from, to);
  }

  bool blocksInput() const {
    const State current = state();
    return current == State::Preparing || current == State::Granted ||
           current == State::Recover || current == State::Fault;
  }

private:
  std::atomic<State> state_{State::Idle};
};
