#include "Note.h"

// Exposes the key's PWM steps to the loop, which writes and removes due steps.
std::vector<Commands> &Note::returnCommands(){
  return this->commandList;
}

// Removes up to index steps from the end of the queue so the scheduler can
// replace a pending waveform. Returns the first removed deadline, or zero if
// none.
uint64_t Note::eraseCommands(uint8_t index){
  if (index == 0 || commandList.empty()) {
    return 0;
  }

  const auto count = index < commandList.size() ? index : commandList.size();
  const auto first = commandList.end() - count;
  const uint64_t startAt = first->getRunAt();
  commandList.erase(first, commandList.end());
  return startAt;
}

// Recognizes a queued normal activation before its surge begins and outputs the
// hold deadline. Lets the scheduler revise short notes while the full stroke is
// still pending.
bool Note::getPendingActivationHoldAt(uint64_t now, uint64_t &holdAt) {
  if (!lastScheduledState || isLastScheduledBB || lastScheduledAt < now || commandList.size() < 3) {
    return false;
  }

  const auto surge = commandList.end() - 3;
  const auto velocity = surge + 1;
  const auto hold = surge + 2;
  if (surge->getRunAt() != lastScheduledAt ||
      velocity->getRunAt() < surge->getRunAt() ||
      hold->getRunAt() < velocity->getRunAt()) {
    return false;
  }

  holdAt = hold->getRunAt();
  return true;
}
// Expands a strike into surge, strength, and hold steps. TD starts the waveform
// in local milliseconds.
void Note::scheduleOn(uint8_t vel, uint64_t TD){
  if(vel > mySettings.MIDI_MIN_VELOCITY){ //velocity has to be larger than the MIN_VELOCITY
#ifdef PIANO_WEBSOCKET
    if (const auto *profile = mySettings.waveformProfile) {
      const auto &key = profile->keys[midiId - mySettings.MIN_NOTE_ID];
      if (key.active) {
        const uint8_t low = key.min <= key.max && key.max <= 127 ? key.min : minVelocity;
        const uint8_t high = key.min <= key.max && key.max <= 127 ? key.max : maxVelocity;
        const uint8_t mapped = low + static_cast<uint16_t>(vel) * (high - low) / 127;
        const uint32_t scaled = static_cast<uint32_t>(mapped) * mySettings.getVolumeScaler() *
          (Settings::waveformKnots - 1);
        const uint32_t position = scaled / 100;
        const uint32_t index = position / 127;
        const uint32_t remainder = position % 127;
        const auto &a = key.points[index];
        const auto &b = key.points[index < Settings::waveformKnots - 1 ? index + 1 : index];
        const auto mix = [remainder](uint8_t low, uint8_t high) -> uint8_t {
          return (low * (127 - remainder) + high * remainder + 63) / 127;
        };
        const uint8_t surgePwm = mix(a.surgePwm, b.surgePwm);
        const uint8_t surgeMs = mix(a.surgeMs, b.surgeMs);
        const uint8_t velocityPwm = mix(a.velocityPwm, b.velocityPwm);
        const uint8_t velocityMs = mix(a.velocityMs, b.velocityMs);
        const uint8_t holdPwm = mix(a.holdPwm, b.holdPwm);
        commandList.push_back(Commands(surgePwm, TD));
        commandList.push_back(Commands(velocityPwm, TD + surgeMs));
        commandList.push_back(Commands(holdPwm, TD + surgeMs + velocityMs));
        setLastScheduledState(true, TD);
        setLastBounceBackState(false);
        return;
      }
    }
#endif
    uint8_t scaledVel = calculateVelocity(vel);
    int duration = velocityDuration(scaledVel);
    int mappedPwm = calculatePWM(scaledVel);
    commandList.push_back(Commands(mySettings.ON_PWM, TD));
    commandList.push_back(Commands(mappedPwm,TD+mySettings.STARTUP_DURATION));
    commandList.push_back(Commands(mySettings.HOLD_PWM, TD+mySettings.STARTUP_DURATION+duration));
    setLastScheduledState(true, TD);
    setLastBounceBackState(false);
  }
}
// Queues the release duty cycle at TD and records the new planned key state.
void Note::scheduleOff(uint64_t TD){
  commandList.push_back(Commands(mySettings.MIN_PWM,TD));
  setLastScheduledState(false, TD);
  setLastBounceBackState(false);
}
// Queues a short bounceback waveform beginning at TD. It includes its own
// release, so it can fit a short strike window without a separate Note Off.
void Note::scheduleBB(int pwm, uint64_t TD){
#ifdef PIANO_WEBSOCKET
  if (const auto *profile = mySettings.waveformProfile) {
    const auto &key = profile->keys[midiId - mySettings.MIN_NOTE_ID];
    if (key.bounceActive) {
      const auto &wave = key.bounce;
      commandList.push_back(Commands(wave.surgePwm, TD));
      commandList.push_back(Commands(wave.velocityPwm, TD + wave.surgeMs));
      const uint64_t end = TD + wave.surgeMs + wave.velocityMs;
      commandList.push_back(Commands(mySettings.MIN_PWM, end));
      setLastScheduledState(false, end);
      setLastBounceBackState(true);
      return;
    }
  }
#endif
  //Serial.println("Schedule Bounce Back");
  commandList.push_back(Commands(mySettings.BB_ON_PWM, TD)); //schedule the command for high current rush
  commandList.push_back(Commands(pwm, TD+mySettings.BB_STARTUP_DURATION)); //schedule the command for velocity stroke
  if(mySettings.BB_HOLD_DURATION > 0){ //only schedule a HOLD if it is greater than 0
    commandList.push_back(Commands(mySettings.HOLD_PWM, TD+mySettings.BB_STARTUP_DURATION+mySettings.BB_VELOCITY_DURATION)); //schedule holding command
  }
  commandList.push_back(Commands(mySettings.MIN_PWM, TD+mySettings.BOUNCEBACK_DURATION)); //release the key after the bounceback
  setLastScheduledState(false, TD+mySettings.BOUNCEBACK_DURATION);
  setLastBounceBackState(true);
}
// Looks up a queued step's PWM by its one-based distance from the back. The
// caller must supply an index within the queue.
int Note::getOldPWM(uint8_t index){
  return this->commandList[commandList.size()-index].getPwm(); //index starts from 1 not 0
}
// Returns the MIDI pitch used to route this key to its driver channel.
byte Note::getMidiId(){
  return this->midiId;
}
// Applies per-key velocity bounds and shared volume to the incoming velocity.
// WebSocket song playback can also use a matching acoustic profile.
uint8_t Note::calculateVelocity(byte midiVelocity){
  uint8_t low = minVelocity;
  uint8_t high = maxVelocity;
#ifdef PIANO_WEBSOCKET
  if (const auto *profile = mySettings.waveformProfile) {
    const auto &key = profile->keys[midiId - mySettings.MIN_NOTE_ID];
    if (key.min <= key.max && key.max <= 127) {
      return key.min + static_cast<uint32_t>(midiVelocity) * mySettings.getVolumeScaler() *
        (key.max - key.min) / (127 * 100);
    }
  }
  if (const auto *profile = mySettings.acousticProfile) {
    const auto &key = profile->keys[midiId - mySettings.MIN_NOTE_ID];
    const bool manual = key.min <= key.max && key.max <= 127;
    if (manual) {
      low = key.min;
      high = key.max;
    }
    constexpr int last = Settings::acousticKnots - 1;
    constexpr int denominator = 127 * 100;
    if (key.curve[0] <= 127 && key.curve[0] >= low && key.curve[last] <= high &&
        profile->minPwm == mySettings.getMinDPWM() &&
        profile->maxPwm == mySettings.getMaxDPWM()) {
      const int target = midiVelocity * mySettings.getVolumeScaler() * last;
      const int index = target / denominator;
      if (index >= last) return key.curve[last];
      const int fraction = target % denominator;
      return (key.curve[index] * (denominator - fraction) +
              key.curve[index + 1] * fraction + denominator / 2) / denominator;
    }
    if (manual) return low + midiVelocity * mySettings.getVolumeScaler() * (high - low) / denominator;
  }
#endif
  uint8_t mappedVel = low + midiVelocity * (high - low) / 127;
  //Serial.print("mapped vel = "); Serial.println(mappedVel);
  //Serial.print("vol scaler = "); Serial.println(mySettings.getVolumeScaler());
  uint8_t scaledVel = round(((double)mappedVel / 100.0) * (double)mySettings.getVolumeScaler());
  //Serial.print("scaled vel = "); Serial.println(scaledVel);
  return scaledVel;
}
// Returns the velocity phase length in milliseconds for a scaled MIDI velocity.
int Note::velocityDuration(uint8_t scaledVelocity) const {
  return round(mySettings.VELOCITY_DURATION - 25 * scaledVelocity / 127.0);
}
// Maps the scaled MIDI velocity linearly into the calibrated duty-cycle range.
uint8_t Note::calculatePWM(uint8_t scaledVelocity){
  //Serial.print("MaxDPWM = "); Serial.println(mySettings.getMaxDPWM());
  //Serial.print("MinDPWM = "); Serial.println(mySettings.getMinDPWM());
  double slope = (mySettings.getMaxDPWM() - mySettings.getMinDPWM()) / 127.0;
  //Serial.print("Slope = "); Serial.println(slope,5);
  uint8_t mappedPWM = mySettings.getMinDPWM() + round((double)scaledVelocity * slope);
  //Serial.print("mappedPWM = "); Serial.println(mappedPWM);
  return mappedPWM;
}
// Records whether the key is currently considered active after output
// processing.
void Note::setNoteState(bool state){
  this->noteState = state;
}
// Returns the key's executed state for release and timeout decisions.
boolean Note::getNoteState(){
  return this->noteState;
}
// Reports whether the last planned waveform was a self-releasing bounceback.
boolean Note::getLastBounceBackState(){
  return this->isLastScheduledBB;
}
// Records the last waveform type so the scheduler can recognize a planned
// bounceback.
void Note::setLastBounceBackState(bool state){
  this->isLastScheduledBB = state;
}
// Returns the local millisecond timestamp recorded with the last planned state.
uint64_t Note::getLastScheduledAt(){
  return this->lastScheduledAt;
}

// Returns the on or off state expected after the last queued transition.
boolean Note::getLastScheduledState(){
  return this->lastScheduledState;
}
  
// Updates the planned key state and its timestamp together for conflict checks.
void Note::setLastScheduledState(bool state, uint64_t timenow){
  this->lastScheduledState = state;
  this->lastScheduledAt = timenow;
}

// Returns this key's upper bound for the local velocity mapping.
uint8_t Note::getMaxVel(){
  return this->maxVelocity;
}
// Returns this key's lower bound for the local velocity mapping.
uint8_t Note::getMinVel(){
  return this->minVelocity;
}


// Updates the upper velocity bound used for future strokes on this key.
void Note::setMaxVel(uint8_t maxVel){
  this->maxVelocity = maxVel;
}
// Updates the lower velocity bound used for future strokes on this key.
void Note::setMinVel(uint8_t minVel){
  this->minVelocity = minVel;
}
