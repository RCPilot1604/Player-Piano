#include "MaintenanceGate.h"

#include <cassert>

int main() {
  using State = MaintenanceGate::State;
  MaintenanceGate gate;
  assert(!gate.blocksInput());

  assert(gate.transition(State::Idle, State::Requested));
  assert(!gate.transition(State::Idle, State::Requested));
  assert(!gate.blocksInput());
  assert(gate.transition(State::Requested, State::Idle));
  assert(!gate.transition(State::Requested, State::Preparing));

  assert(gate.transition(State::Idle, State::Requested));
  assert(gate.transition(State::Requested, State::Rejected));
  assert(!gate.blocksInput());
  assert(gate.transition(State::Rejected, State::Idle));

  assert(gate.transition(State::Idle, State::Requested));
  assert(gate.transition(State::Requested, State::Preparing));
  assert(gate.blocksInput());
  assert(gate.transition(State::Preparing, State::Recover));
  assert(!gate.transition(State::Preparing, State::Granted));
  assert(!gate.transition(State::Preparing, State::Fault));
  assert(gate.blocksInput());
  assert(gate.transition(State::Recover, State::Idle));
  assert(!gate.blocksInput());

  assert(gate.transition(State::Idle, State::Requested));
  assert(gate.transition(State::Requested, State::Preparing));
  assert(gate.transition(State::Preparing, State::Granted));
  assert(gate.blocksInput());
  assert(gate.transition(State::Granted, State::Recover));
  assert(gate.transition(State::Recover, State::Fault));
  assert(gate.blocksInput());
  assert(!gate.transition(State::Idle, State::Requested));
}
