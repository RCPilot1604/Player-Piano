#include <Arduino.h>

#include "PianoOta.h"
#include "WebPlayback.h"

#include "PlaybackClock.h"

#include <algorithm>
#include <vector>
#include <iterator>
#include <ArduinoNvs.h>

#include "Note.h"
#include "Settings.h"

Settings mySettings;  //create a settings object

//#define SERIAL_DEBUG_SCHEDULE
// #define SERIAL_DEBUG_COMMAND
// #define SERIAL_DEBUG_NOTECOUNTER
// #define SERIAL_DEBUG_PCA
#define BOARD_ONE
#define BOARD_TWO
#define BOARD_THREE
#define BOARD_FOUR
#define BOARD_FIVE
#define BOARD_SIX

#define PCA_CONNECTED  //uncomment for code uploaded to final PCB

#include <Wire.h>
#include <PCA9635.h>
#include <driver/gpio.h>

#ifdef PCA_CONNECTED
  #ifdef BOARD_ONE  
    PCA9635 board_one(0x40);  
  #endif
  #ifdef BOARD_TWO
    PCA9635 board_two(0x41);
  #endif
  #ifdef BOARD_THREE
    PCA9635 board_three(0x42);
  #endif
  #ifdef BOARD_FOUR
    PCA9635 board_four(0x43);
  #endif
  #ifdef BOARD_FIVE 
    PCA9635 board_five(0x44);
  #endif
  #ifdef BOARD_SIX
    PCA9635 board_six(0x45);
  #endif
#endif


std::vector<Note> notes;  //create a vector of type Note object. This stores the STATE OF INDIVIDUAL NOTES

uint8_t counter = 0;  //initialize a counter that holds the total number of notes that are ON
uint8_t oldCounter = 0;
unsigned long commandTimer = 0;

// Schedules a strike at TD (local milliseconds). Compare the current key state
// with the queued state to decide whether to keep a normal stroke, revise a
// pending stroke, or fit a short bounceback into the available time.
void ScheduleOn(uint8_t id, uint8_t velocity, uint64_t TD) {
  if (id >= mySettings.MIN_NOTE_ID && id <= mySettings.MAX_NOTE_ID &&
      static_cast<size_t>(id - mySettings.MIN_NOTE_ID) < notes.size()) {
    Note &note = notes[id - mySettings.MIN_NOTE_ID];
    bool noteState = note.getNoteState();
    bool lastScheduledState = note.getLastScheduledState();
    uint64_t lastScheduledAt = note.getLastScheduledAt();
    bool isPreviousNoteBB = note.getLastBounceBackState(); //find out if the last scheduled note is a bounceback note
  
// #ifdef SERIAL_DEBUG_SCHEDULE
//     Serial.print(millis());
//     Serial.print(" - ScheduleOn: ID - ");
//     Serial.print(id);
//     Serial.print(", Note state - ");
//     Serial.print(noteState);
//     Serial.print(", Last Sched State - ");
//     Serial.print(lastScheduledState);
//     Serial.print(", Last Sched At - ");
//     Serial.print(lastScheduledAt);
//     Serial.print(", calc Vel - ");
//     Serial.println(velocity);
// #endif

    if (noteState) {                                                //if note is ON (note is being played)
      if (lastScheduledState) {                                     //if last scheduled state is ON
        assert(isPreviousNoteBB == false);                          //if last scheduled state is ON, then the last scheduled note cannot be a BB
        if (lastScheduledAt < playbackMillis()) {                           //the last scheduled state has already been executed
          note.scheduleOff(TD - mySettings.DEACTIVATION_DURATION);  //schedule a deactivation just in time for the new activation
          note.scheduleOn(velocity, TD);                            //schedule the activation for the new note normally
#ifdef SERIAL_DEBUG_SCHEDULE
          Serial.println("ON: NoteState = ON, LastSched = ON, lastSched command has been executed");
#endif
          } else { //note has not been executed
            if(!isPreviousNoteBB){
              if (lastScheduledAt < TD - (mySettings.ACTIVATION_DURATION + mySettings.DEACTIVATION_DURATION)) {
              //there is sufficient time for the note to activate and deactivate
              note.scheduleOff(TD - mySettings.DEACTIVATION_DURATION);  //schedule a deactivation just in time for the new activation
              note.scheduleOn(velocity, TD);                            //schedule the activation for the new note normally
    #ifdef SERIAL_DEBUG_SCHEDULE
              Serial.println("ON: NoteState = ON, LastSched = ON, sufficient time for note to act and deact");
    #endif
            } else {
              //there is insufficient time for note to activate and deactivate
              if (lastScheduledAt < TD - mySettings.BOUNCEBACK_DURATION) {
                //there is sufficient time for a bounceback
                int oldPwm = note.getOldPWM(2);  //get the old activation PWM; note that we substract 2 because the velocity phase is 2nd last command
                uint64_t oldTD = note.eraseCommands(3);           //erase the activation command
                note.scheduleBB(oldPwm, oldTD); //get the initial time of the activation command and schedule BB at that time
                note.scheduleOn(velocity, TD);
    #ifdef SERIAL_DEBUG_SCHEDULE
                Serial.println("ON: NoteState = ON, LastSched = ON, sufficient time for bounceback");
    #endif
              } else {
    //do nothing, let the original activation carry on
    #ifdef SERIAL_DEBUG_SCHEDULE
                Serial.println("ON: NoteState = ON, LastSched = ON, no time for bounceback");
    #endif
              }
            }
          } else { //previous note is a Bounceback
            if(lastScheduledAt > TD - mySettings.BOUNCEBACK_DURATION){ //there is no time to schedule a new bounceback
              ; //do nothing
            } else {
              note.scheduleBB(velocity, TD); //schedule another bounceback
            }
          }
        }
      } else {                                                          //if last scheduled state is OFF
        if(isPreviousNoteBB){ //the previous note is already a bounceback command. 
          if(lastScheduledAt > TD - mySettings.BOUNCEBACK_DURATION){ //there is no time to schedule a new bounceback
            ; //do not schedule anything
          } else {
            note.scheduleBB(velocity, TD);
          }
        } else { //previous note is not a bounceback command
          if (lastScheduledAt > TD - mySettings.DEACTIVATION_DURATION) {  //if there is insufficient time for the note to deactivate before the new note
            note.eraseCommands(1);                                        //delete the latest deactivation command
            note.scheduleOff(TD - mySettings.DEACTIVATION_DURATION);      //bring forward the deactivation JIT for the new note by creating a new deactivation command
  #ifdef SERIAL_DEBUG_SCHEDULE
            Serial.println("ON: NoteState = ON, LastSched = OFF, no time for deact");
  #endif
          } else {
  #ifdef SERIAL_DEBUG_SCHEDULE
            Serial.println("ON: NoteState = ON, LastSched = OFF, sufficient time for deact");
  #endif
          }
          note.scheduleOn(velocity, TD);  //schedule the activation for the new note normally
        } 
      }
    } else { //if the note to be scheduled is OFF
      if (lastScheduledState) { 
        assert(isPreviousNoteBB == false); //if last note is ON then it cannot be a bounce back command                                                                        //if last scheduled state is ON
        if (lastScheduledAt < TD - mySettings.ACTIVATION_DURATION - mySettings.DEACTIVATION_DURATION) {  //there is sufficient time to schedule the activation and deactivation
          note.scheduleOff(TD - mySettings.DEACTIVATION_DURATION);                                       //create a JIT deactivation command
          note.scheduleOn(velocity, TD);
#ifdef SERIAL_DEBUG_SCHEDULE
          Serial.println("ON: NoteState = OFF, LastSched = ON, sufficient time for activ and deact");
#endif
        } else {                                                        //there is insufficient time to schedule the activation and deactivation
          if (lastScheduledAt > TD - mySettings.BOUNCEBACK_DURATION) {  //AND there is insufficient time to schedule a bounceback
//do nothing, we leave the current activation to carry on, treating this new note as impossible to schedule
#ifdef SERIAL_DEBUG_SCHEDULE
            Serial.println("ON: NoteState = OFF, LastSched = ON, insufficient time to schedule a bounceback");
#endif
          } else {  //there is sufficient time to schedule a bounceback
            //we go ahead and schedule a bounceback
            int oldPwm = note.getOldPWM(2);            //we save out the old PWM value before we delete it
            uint64_t oldTD = note.eraseCommands(3);                     //delete the latest activation command (delete the last 3 -> Surge, Velocity, Holding)
            note.scheduleBB(oldPwm, oldTD);   //schedule a bounceback to replace the initial activation
            note.scheduleOn(velocity, TD);
#ifdef SERIAL_DEBUG_SCHEDULE
            Serial.println("ON: NoteState = OFF, LastSched = ON, sufficient time to schedule a bounceback");
#endif
          }
        }
      } else {                             //the last scheduled state is OFF
        if (lastScheduledAt < playbackMillis()) {  //if the off command has already been executed (i.e there is no further off command scheduled)
#ifdef SERIAL_DEBUG_SCHEDULE
          Serial.println("ON: NoteState = OFF, LastSched = OFF, last scheduled cmd has already been executed");
#endif
          note.scheduleOn(velocity, TD);  //schedule the activation normally
        } else { //if the off command has not already been executed
          if(!isPreviousNoteBB){ //if the previous note is not a bounceback command
            if (lastScheduledAt > TD - mySettings.DEACTIVATION_DURATION) {                //there is insufficient time for the note to deactivate
              int oldPwm = note.getOldPWM(3);                                             //we save out the old PWM value before we delete it
              uint64_t oldTD = note.eraseCommands(4);                                                      //delete the latest deactivation command AND the activation command
              note.scheduleBB(oldPwm, oldTD);  //schedule a bounceback to replace the initial activation
  #ifdef SERIAL_DEBUG_SCHEDULE
              Serial.println("ON: NoteState = OFF, LastSched = OFF, act+deact command scheduled, no time for note to deactivate");
  #endif
            } else { //there is sufficient time for the note to deactivate
  #ifdef SERIAL_DEBUG_SCHEDULE
              Serial.println("ON: NoteState = OFF, LastSched = OFF, act+deact command scheduled, sufficient time for note to deactivate");
  #endif
              note.scheduleOn(velocity, TD); //schedule the note to turn on after it deactivates

            }
          } else { //if the previous note is a bounceback command
            if(lastScheduledAt > TD - mySettings.BOUNCEBACK_DURATION){ //bounceback will not finish in time
              ; //do not schedule anything
#ifdef SERIAL_DEBUG_SCHEDULE
              Serial.println("ON: NoteState = OFF, LastSched = OFF, bounceback will not finish in time");
#endif
            } else { //bounceback will finish in time
#ifdef SERIAL_DEBUG_SCHEDULE
              Serial.println("ON: NoteState = OFF, LastSched = OFF, bounceback will finish in time, schedule normally");
#endif
              note.scheduleOn(velocity, TD);
            }
          }
        }
      }
    }
  } else {
#ifdef SERIAL_DEBUG_SCHEDULE
    Serial.println("Note is not in range, no schedule!");
#endif
  }
}
// Schedules a release at TD (local milliseconds). Resolve the release against
// any queued activation so a short note can finish its strike or use a self-
// releasing bounceback.
void ScheduleOff(uint8_t id, uint64_t TD) {
  if (id >= mySettings.MIN_NOTE_ID && id <= mySettings.MAX_NOTE_ID &&
      static_cast<size_t>(id - mySettings.MIN_NOTE_ID) < notes.size()) {
    Note &note = notes[id - mySettings.MIN_NOTE_ID];
    bool noteState = note.getNoteState();
    bool lastScheduledState = note.getLastScheduledState();
    uint64_t lastScheduledAt = note.getLastScheduledAt();
    const uint64_t now = playbackMillis();

// #ifdef SERIAL_DEBUG_SCHEDULE
//     Serial.print(millis());
//     Serial.print(" - ScheduleOff: ID - ");
//     Serial.print(id);
//     Serial.print(", Note state - ");
//     Serial.print(noteState);
//     Serial.print(", Last Sched State - ");
//     Serial.print(lastScheduledState);
//     Serial.print(", Last Sched At - ");
//     Serial.print(lastScheduledAt);
//     Serial.print(", calc Vel - ");
//     Serial.print(velocity);
//     Serial.println();
// #endif

    if (noteState) {             //if note is ON (note is being played)
      if (lastScheduledState) {  //if last scheduled state is ON
        if (lastScheduledAt < playbackMillis()) {
#ifdef SERIAL_DEBUG_SCHEDULE
          Serial.println("OFF: NoteState = ON, LastSched = ON, last scheduled cmd has alr been executed");
#endif
          note.scheduleOff(TD);                                              //schedule a deactivation normally
        } else if (lastScheduledAt > TD - mySettings.BOUNCEBACK_DURATION) {  //there is insufficient time to schedule a bounceback
          note.eraseCommands(3);                                             //erase the last activation command; there is no time for it to happen
#ifdef SERIAL_DEBUG_SCHEDULE
          Serial.println("OFF: NoteState = ON, LastSched = ON, insufficient time for bounceback");
#endif
        } else {
          int oldPwm = note.getOldPWM(2);  //we save out the old PWM value before we delete it
          uint64_t oldTD = note.eraseCommands(3);
          note.scheduleBB(oldPwm, oldTD);  //schedule a bounceback to replace the initial activation
#ifdef SERIAL_DEBUG_SCHEDULE
          Serial.println("OFF: NoteState = ON, LastSched = ON, sufficient time for bounceback");
#endif
        }


      } else {  //if last scheduled state is OFF
#ifdef SERIAL_DEBUG_SCHEDULE
        Serial.println("OFF: NoteState = ON, LastSched = OFF, letting deactivation carry out");
#endif
      }
    } else {                                                          //if the note is OFF
      if (lastScheduledState) {                                       //if last scheduled state is ON
        uint64_t holdAt;
        const bool holdConflictsWithRelease =
            note.getPendingActivationHoldAt(now, holdAt) && holdAt >= TD;
        if (lastScheduledAt < TD - mySettings.ACTIVATION_DURATION && !holdConflictsWithRelease) {
          note.scheduleOff(TD);                                       //schedule the deactivation normally
#ifdef SERIAL_DEBUG_SCHEDULE
          Serial.println("OFF: NoteState = OFF, LastSched = ON, sufficient time for activation");
#endif
        } else {                                                        //the full activation does not fit before release
          if (lastScheduledAt < TD - mySettings.BOUNCEBACK_DURATION) {  //if there is sufficient time to schedule a bounceback
            int oldPwm = note.getOldPWM(2);                             //we save out the oldPwm value from the activation command before we delete it
            uint64_t oldTD = note.eraseCommands(3);                                      //delete the latest activation command
            note.scheduleBB(oldPwm, oldTD);                   //schedule a bounceback command to play the note quickly
#ifdef SERIAL_DEBUG_SCHEDULE
            Serial.println("OFF: NoteState = OFF, LastSched = ON, sufficient time for bounceback");
#endif
          } else {                  //there is insufficient time for bounceback
            note.eraseCommands(3);  //delete the latest activation command
//we will ignore the previous activation command
#ifdef SERIAL_DEBUG_SCHEDULE
            Serial.println("OFF: NoteState = OFF, LastSched = ON, insufficient time for bounceback");
#endif
          }
        }
      } else {  //the last scheduled state is OFF
//do nothing. We will let the deactivation follow through
#ifdef SERIAL_DEBUG_SCHEDULE
        Serial.println("OFF: NoteState = OFF, LastSched = OFF, letting deactivation proceed");
#endif
      }
    }
  } else {
#ifdef SERIAL_DEBUG_SCHEDULE
    Serial.println("Note is not in range, not schedule!");
#endif
  }
}
#ifdef PCA_CONNECTED
static bool initializeBoard(PCA9635 &board, const char *name) {
  if (board.configure(PCA963X_MODE1_NONE, PCA963X_MODE2_TOTEMPOLE) != PCA963X_OK) {
    Serial.printf("PCA9635 %s configuration failed\n", name);
    return false;
  }
  constexpr uint8_t allChannelsPwm = 0b10101010;
  for (uint8_t reg = 0; reg < 4; ++reg) {
    if (board.writeLedOut(reg, allChannelsPwm) != PCA963X_OK) {
      Serial.printf("PCA9635 %s LEDOUT%u write failed\n", name, reg);
      return false;
    }
  }
  return true;
}
#endif

// Core 1 owns PWM writes and actuator power.
static bool zeroActuators() {
#ifdef PCA_CONNECTED
  uint8_t zero[16]{};
  bool ok = true;
  #ifdef BOARD_ONE
    ok = (board_one.writeN(0, zero, sizeof(zero)) == PCA963X_OK) && ok;
  #endif
  #ifdef BOARD_TWO
    ok = (board_two.writeN(0, zero, sizeof(zero)) == PCA963X_OK) && ok;
  #endif
  #ifdef BOARD_THREE
    ok = (board_three.writeN(0, zero, sizeof(zero)) == PCA963X_OK) && ok;
  #endif
  #ifdef BOARD_FOUR
    ok = (board_four.writeN(0, zero, sizeof(zero)) == PCA963X_OK) && ok;
  #endif
  #ifdef BOARD_FIVE
    ok = (board_five.writeN(0, zero, sizeof(zero)) == PCA963X_OK) && ok;
  #endif
  #ifdef BOARD_SIX
    const bool boardSixCleared = board_six.writeN(0, zero, sizeof(zero)) == PCA963X_OK;
    if (!boardSixCleared) Serial.println("PCA9635 0x45 output clear failed");
    ok = boardSixCleared && ok;
  #endif
  return ok;
#else
  return false;
#endif
}

static bool actuatorsInitialized = false;

// Load the per-key fallback limits saved by earlier firmware.
static void initializeNotes() {
  ArduinoNvs storage;
  const bool storageReady = storage.begin("settings");
  notes.reserve(mySettings.MAX_NOTE_ID - mySettings.MIN_NOTE_ID + 1);
  for (int note = mySettings.MIN_NOTE_ID; note <= mySettings.MAX_NOTE_ID; ++note) {
    const String noteIndex = String(note - mySettings.MIN_NOTE_ID);
    const auto savedMax = storageReady ? storage.getInt("MAX_" + noteIndex) : 0;
    const auto savedMin = storageReady ? storage.getInt("MIN_" + noteIndex) : 0;
    const auto maxVelocity = savedMax > 0 && savedMax <= mySettings.MIDI_MAX_VELOCITY
      ? savedMax : mySettings.MIDI_MAX_VELOCITY;
    const auto minVelocity = savedMin > 0 && savedMin <= maxVelocity
      ? savedMin : mySettings.MIDI_MIN_VELOCITY;
    notes.emplace_back(mySettings, note, maxVelocity, minVelocity);
  }
  if (storageReady) storage.close();
  mySettings.setMinDPWM(mySettings.MIN_PWM);
  mySettings.setMaxDPWM(mySettings.MAX_PWM);
}

// Initializes the note state, input transport, and configured PWM boards. Zeros
// the board outputs before allowing actuator power.
void setup() {
  // Set the output latch low before enabling the actuator supply pin.
  gpio_set_level(static_cast<gpio_num_t>(mySettings.SOLENOID_ON_PIN), 0);
  pinMode(mySettings.SOLENOID_ON_PIN, OUTPUT);
#ifdef PIANO_PLAYBACK_TRACE
  Serial.begin(460800);
#else
  Serial.begin(115200);
#endif
  Serial.println("Ready");
  Wire.begin(21, 22);
  
  //update other misc variables:
  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, LOW);

  //set the Solenoids to OFF to prevent them from going ON on power up
  ESP_REG(0x3FF44024) = (uint32_t)0x6000000;
  ESP_REG(0x3FF48484) = (uint32_t)0xC0000800;
  ESP_REG(0x3FF48488) = (uint32_t)0xC0000800;
  ESP_REG(0x3FF49024) = (uint32_t)0x2E00;
  ESP_REG(0x3FF49028) = (uint32_t)0x2E00;
  digitalWrite(mySettings.SOLENOID_ON_PIN, LOW);

  pianoOta::loadConfiguration();

#ifdef PCA_CONNECTED
  bool driverModesReady = true;
  #ifdef BOARD_ONE
    driverModesReady = initializeBoard(board_one, "0x40") && driverModesReady;
  #endif
  #ifdef BOARD_TWO
    driverModesReady = initializeBoard(board_two, "0x41") && driverModesReady;
  #endif
  #ifdef BOARD_THREE
    driverModesReady = initializeBoard(board_three, "0x42") && driverModesReady;
  #endif
  #ifdef BOARD_FOUR
    driverModesReady = initializeBoard(board_four, "0x43") && driverModesReady;
  #endif
  #ifdef BOARD_FIVE
    driverModesReady = initializeBoard(board_five, "0x44") && driverModesReady;
  #endif
  #ifdef BOARD_SIX
    driverModesReady = initializeBoard(board_six, "0x45") && driverModesReady;
  #endif
  delay(100);
  actuatorsInitialized = zeroActuators() && driverModesReady;
  if (!actuatorsInitialized) Serial.println("PCA9635 startup failed; actuator power remains off");
#ifdef SERIAL_DEBUG_PCA
  Serial.println("Done setting up PCA9635");
#endif
  //add more boards

#endif
  initializeNotes();
  delay(2000);           //wait for everything to stabilize first

#ifdef PCA_CONNECTED
  //now that we have set all the solenoids to low, we check if all of the boards are connected and set to low
  mySettings.setSolenoidState(actuatorsInitialized);
#ifdef SERIAL_DEBUG_PCA
  Serial.print("All PCA boards connected state is: ");
  Serial.println(actuatorsInitialized ? "TRUE" : "FALSE");
  Serial.print("setting solenoid to: ");
  Serial.println(actuatorsInitialized ? "ON" : "OFF");
#endif
#endif
  webPlayback::begin(actuatorsInitialized);
}
// Maps a MIDI note to its enabled PCA9635 board and reversed channel order,
// then writes the duty cycle over I2C.
void writeNotePwm(uint8_t midiId, uint8_t pwm) {
#ifdef PCA_CONNECTED
#ifdef BOARD_ONE
  if (midiId >= mySettings.BOARD_1_MIN_ID && midiId <= mySettings.BOARD_1_MAX_ID) {
    board_one.write1(mySettings.BOARD_1_MAX_ID - midiId, pwm);
    return;
  }
#endif
#ifdef BOARD_TWO
  if (midiId >= mySettings.BOARD_2_MIN_ID && midiId <= mySettings.BOARD_2_MAX_ID) {
    board_two.write1(mySettings.BOARD_2_MAX_ID - midiId, pwm);
    return;
  }
#endif
#ifdef BOARD_THREE
  if (midiId >= mySettings.BOARD_3_MIN_ID && midiId <= mySettings.BOARD_3_MAX_ID) {
    board_three.write1(mySettings.BOARD_3_MAX_ID - midiId, pwm);
    return;
  }
#endif
#ifdef BOARD_FOUR
  if (midiId >= mySettings.BOARD_4_MIN_ID && midiId <= mySettings.BOARD_4_MAX_ID) {
    board_four.write1(mySettings.BOARD_4_MAX_ID - midiId, pwm);
    return;
  }
#endif
#ifdef BOARD_FIVE
  if (midiId >= mySettings.BOARD_5_MIN_ID && midiId <= mySettings.BOARD_5_MAX_ID) {
    board_five.write1(mySettings.BOARD_5_MAX_ID - midiId, pwm);
    return;
  }
#endif
#ifdef BOARD_SIX
  if (midiId >= mySettings.BOARD_6_MIN_ID && midiId <= mySettings.BOARD_6_MAX_ID) {
    // Each board starts at channel 15. BOARD_SIX uses only the first eight
    // positions of that 16-channel span: MIDI 101 -> 15, MIDI 108 -> 8.
    const uint8_t channel = 15 - (midiId - mySettings.BOARD_6_MIN_ID);
#ifdef PIANO_PLAYBACK_TRACE
    Serial.printf("boardSixPwm,%u,%u,%u\n", midiId, channel, pwm);
#endif
    if (board_six.write1(channel, pwm) != PCA963X_OK) {
      Serial.printf("PCA9635 0x45 channel %u PWM write failed\n", channel);
    }
    return;
  }
#endif
#endif
}

bool calibrationKeyEnabled(uint8_t id) {
#ifdef PCA_CONNECTED
#ifdef BOARD_ONE
  if (id >= mySettings.BOARD_1_MIN_ID && id <= mySettings.BOARD_1_MAX_ID) return true;
#endif
#ifdef BOARD_TWO
  if (id >= mySettings.BOARD_2_MIN_ID && id <= mySettings.BOARD_2_MAX_ID) return true;
#endif
#ifdef BOARD_THREE
  if (id >= mySettings.BOARD_3_MIN_ID && id <= mySettings.BOARD_3_MAX_ID) return true;
#endif
#ifdef BOARD_FOUR
  if (id >= mySettings.BOARD_4_MIN_ID && id <= mySettings.BOARD_4_MAX_ID) return true;
#endif
#ifdef BOARD_FIVE
  if (id >= mySettings.BOARD_5_MIN_ID && id <= mySettings.BOARD_5_MAX_ID) return true;
#endif
#ifdef BOARD_SIX
  if (id >= mySettings.BOARD_6_MIN_ID && id <= mySettings.BOARD_6_MAX_ID) return true;
#endif
#endif
  return false;
}

bool calibrationKeysIdle() {
  for (Note &note : notes) {
    if (note.getNoteState() || !note.returnCommands().empty()) return false;
  }
  return true;
}

Note &calibrationKey(uint8_t id) {
  return notes[id - mySettings.MIN_NOTE_ID];
}

static void releaseNote(Note &note, uint64_t now) {
  if (note.getNoteState()) {
    webPlayback::recordOutput(note.getMidiId(), 0, now);
    writeNotePwm(note.getMidiId(), 0);
  }
  note.returnCommands().clear();
  note.setNoteState(false);
  note.setLastScheduledState(false, now);
  note.setLastBounceBackState(false);
}

void PlayFreePlayKey(uint8_t id, bool pressed) {
  if (id < mySettings.MIN_NOTE_ID || id > mySettings.MAX_NOTE_ID) return;
  const size_t index = id - mySettings.MIN_NOTE_ID;
  if (index >= notes.size()) return;
  Note &note = notes[index];
  const uint64_t now = playbackMillis();
  if (pressed) {
    const uint64_t readyAt = note.getLastScheduledAt() + mySettings.DEACTIVATION_DURATION;
    note.scheduleOn(mySettings.MIDI_MAX_VELOCITY, std::max(now, readyAt));
  } else {
    releaseNote(note, now);
  }
}

// Releases active keys and clears their pending PWM steps when playback stops.
void ReleasePlayback() {
  const uint64_t now = playbackMillis();
  for (Note &note : notes) {
    releaseNote(note, now);
  }
}

static bool maintenanceIdle() {
  return webPlayback::actuatorsIdle() && calibrationKeysIdle();
}

static bool prepareMaintenance() {
  digitalWrite(mySettings.SOLENOID_ON_PIN, LOW);
  mySettings.setSolenoidState(false);
  mySettings.setSolenoidLastState(false);
  webPlayback::discardCommands();
  ReleasePlayback();
  return zeroActuators();
}

static bool recoverMaintenance() {
  webPlayback::discardCommands();
  const bool ready = zeroActuators();
  mySettings.setSolenoidState(ready);
  return ready;
}

// Services input and runs due PWM steps on the Arduino loop. Also handles timed
// releases and changes to the actuator power state.
void loop() {
  if (pianoOta::poll(maintenanceIdle, prepareMaintenance, recoverMaintenance, actuatorsInitialized)) {
    webPlayback::discardCommands();
    delay(1);
    return;
  }
  webPlayback::poll(mySettings);
  counter = 0;                                              //reset the counter
  const uint64_t now = playbackMillis();
  for (auto it = notes.begin(); it != notes.end(); it++) {  //iterate through the vector of notes
    //declare variables we will be using
    uint8_t midiId = it->getMidiId();  //we need the midiId for a bunch of things
    boolean noteState = it->getNoteState();
    boolean lastScheduledState = it->getLastScheduledState();
    uint64_t lastScheduledAt = it->getLastScheduledAt();

    //count current number of notes that are on and check for notes that have timed out
    if (noteState) {
      counter++;
      if (lastScheduledState && now > lastScheduledAt && now - lastScheduledAt > mySettings.NOTE_TIMEOUT) {
        //if the last scheduled state is ON i.e it is not scheduled to turn off AND the last time it was turned on was more than 10s ago:
        it->scheduleOff(now + mySettings.DELAY_TIME);  //schedule an off command to turn the note off
#ifdef SERIAL_DEBUG_COMMAND
        Serial.print("Note: ");
        Serial.print(midiId);
        Serial.print(" was last schedAt: ");
        Serial.print(millis() + mySettings.DELAY_TIME);
        Serial.println(", auto off");
#endif
      }
    }

    std::vector<Commands> &noteCommands = it->returnCommands();
    for (auto command = noteCommands.begin(); command != noteCommands.end();) {
      if (command->getRunAt() > playbackMillis()) {
        ++command;
        continue;
      }
      const uint8_t pwm = command->getPwm();
      webPlayback::recordOutput(midiId, pwm, command->getRunAt());
      writeNotePwm(midiId, pwm);
      it->setNoteState(pwm > mySettings.MIN_PWM);
      command = noteCommands.erase(command);
    }
  }

#ifdef SERIAL_DEBUG_NOTECOUNTER
  if (counter != oldCounter) {
    Serial.print("Current Notes ON: ");
    Serial.println(counter);
    oldCounter = counter;
  }
#endif

  webPlayback::finishFrame();
  //check to see if the solenoid state has changed, and update the state accordingly
  boolean solenoidState = mySettings.getSolenoidState();
  if (mySettings.getSolenoidLastState() != solenoidState) {
    digitalWrite(mySettings.SOLENOID_ON_PIN, solenoidState);
    Serial.print("Turning solenoid ");
    Serial.println(solenoidState ? "ON" : "OFF");
    mySettings.setSolenoidLastState(solenoidState);
  }
}
