#pragma once
#include <Arduino.h>
#include <stdint.h>
#include <vector>
#include <iterator>
#include "Settings.h"
#include "Commands.h"
#include "PlaybackClock.h"

#ifndef NOTE_H
#define NOTE_H
// Owns one key's velocity calibration and queued actuator waveform. The
// scheduler uses queued state to plan strokes and executed state to track the
// physical output.
class Note{
  private: 
    Settings &mySettings; //create a settings object
    std::vector<Commands> commandList{}; //create a vector of type Command object. This list a list of commands to be executed for this specific note
    uint8_t midiId;
    uint8_t maxVelocity;
    uint8_t minVelocity;
    
    bool noteState;
    bool lastScheduledState; //the state of the last scheduled note (ON/OFF)
    uint64_t lastScheduledAt; //The timestamp of when a note was last scheduled
    bool isLastScheduledBB; 
    
  public:
    // Creates an idle key bound to the shared settings and its saved MIDI
    // velocity bounds.
    Note(Settings &mySettings, uint8_t midiId, uint8_t maxVelocity, uint8_t minVelocity) 
    : mySettings(mySettings), midiId(midiId), maxVelocity(maxVelocity), minVelocity(minVelocity), noteState(false), lastScheduledState(false), lastScheduledAt(playbackMillis()), isLastScheduledBB(false) {}

    std::vector<Commands> &returnCommands();
    
    void scheduleOn(uint8_t vel, uint64_t TD);
    void scheduleOff(uint64_t TD);
    void scheduleBB(int pwm, uint64_t TD);
    bool getPendingActivationHoldAt(uint64_t now, uint64_t &holdAt);
    int getOldPWM(uint8_t index);
    uint64_t getTD(uint8_t index);
    uint64_t eraseCommands(uint8_t index);
    
    void setNoteState(bool state);
    bool getNoteState();
    bool getLastBounceBackState();
    void setLastBounceBackState(bool state);
    
    void setLastScheduledState(bool state, uint64_t timenow);
    bool getLastScheduledState();
    
    uint64_t getLastScheduledAt();
    //set last scheduled at is handled by setLastScheduledState
    
    uint8_t getMidiId();
    uint8_t getMaxVel();
    uint8_t getMinVel();
    void setMaxVel(uint8_t maxVel);
    void setMinVel(uint8_t minVel);
    int getActivationTime();
    int getDeactivationTime();
    int getPulseDuration();
    uint8_t calculateVelocity(uint8_t midiVelocity);
    uint8_t calculatePWM(uint8_t scaledVelocity);
    int velocityDuration(uint8_t scaledVelocity) const;
};
#endif
