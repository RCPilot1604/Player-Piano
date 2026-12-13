#include <Arduino.h>

#ifdef PIANO_WEBSOCKET
#include "WebPlayback.h"
#else
#include <BLEMIDI_Transport.h>
#include <hardware/BLEMIDI_ESP32_NimBLE.h>
#endif

#include "PlaybackClock.h"

#include <algorithm>
#include <vector>
#include <iterator>
#include <ArduinoNvs.h>

#include "Note.h"
#include "Settings.h"

Settings mySettings;  //create a settings object

#ifndef PIANO_WEBSOCKET
#define SERIAL_DEBUG_RECEIVED
#endif
//#define SERIAL_DEBUG_SCHEDULE
// #define SERIAL_DEBUG_COMMAND
// #define SERIAL_DEBUG_NOTECOUNTER
// #define SERIAL_DEBUG_PCA
#define BOARD_ONE
#define BOARD_TWO
#define BOARD_THREE
#define BOARD_FOUR
#define BOARD_FIVE
//#define BOARD_SIX

#define PCA_CONNECTED  //uncomment for code uploaded to final PCB

#define LED_BUILTIN 2

#include <Wire.h>
#include <PCA9635.h>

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

#ifndef PIANO_WEBSOCKET
BLEMIDI_CREATE_INSTANCE("Player Piano", MIDI)
#endif

std::vector<Note> notes;  //create a vector of type Note object. This stores the STATE OF INDIVIDUAL NOTES

uint8_t counter = 0;  //initialize a counter that holds the total number of notes that are ON
uint8_t oldCounter = 0;
unsigned long commandTimer = 0;

// Lights the connection LED when the BLE MIDI transport is connected.
void OnConnected() {
  digitalWrite(LED_BUILTIN, HIGH);
}

// Clears the connection LED when the BLE MIDI peer disconnects.
void OnDisconnected() {
  digitalWrite(LED_BUILTIN, LOW);
}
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
// Routes BLE strikes through the shared scheduler using arrival time plus
// lookahead.
void OnNoteOn(uint8_t channel, uint8_t note, uint8_t velocity) {
#ifdef SERIAL_DEBUG_RECEIVED
  Serial.print(millis());
  Serial.print(" - Received ON: Note ");
  Serial.print(note);
  Serial.print(" on Channel ");
  Serial.print(channel);
  Serial.print(" with velocity ");
  Serial.println(velocity);
#endif
  ScheduleOn(note, velocity, playbackMillis() + mySettings.DELAY_TIME);
}

// Routes a BLE release through the shared scheduler using the same local
// lookahead as BLE strikes.
void OnNoteOff(uint8_t channel, uint8_t note, uint8_t velocity) {
#ifdef SERIAL_DEBUG_RECEIVED
  Serial.print(millis());
  Serial.print(" - Received OFF: Note ");
  Serial.print(note);
  Serial.print(" on Channel ");
  Serial.print(channel);
  Serial.print(" with velocity ");
  Serial.println(velocity);
#endif
  ScheduleOff(note, playbackMillis() + mySettings.DELAY_TIME);
}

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
#ifdef PIANO_PLAYBACK_TRACE
  Serial.begin(460800);
#else
  Serial.begin(115200);
#endif
  Serial.println("Ready");
  //Setup I2C
  Wire.begin(21,22);
  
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

#ifndef PIANO_WEBSOCKET
  MIDI.begin(MIDI_CHANNEL_OMNI);

  BLEMIDI.setHandleConnected(OnConnected);
  BLEMIDI.setHandleDisconnected(OnDisconnected);
  MIDI.setHandleNoteOn(OnNoteOn);
  MIDI.setHandleNoteOff(OnNoteOff);
#endif

#ifdef PCA_CONNECTED
  #ifdef BOARD_ONE
    board_one.begin(PCA963X_MODE1_NONE, PCA963X_MODE2_TOTEMPOLE);
    board_one.setLedDriverModeAll(PCA963X_LEDPWM);
  #endif
  #ifdef BOARD_TWO
    board_two.begin(PCA963X_MODE1_NONE, PCA963X_MODE2_TOTEMPOLE);
    board_two.setLedDriverModeAll(PCA963X_LEDPWM);
  #endif
  #ifdef BOARD_THREE
    board_three.begin(PCA963X_MODE1_NONE, PCA963X_MODE2_TOTEMPOLE);
    board_three.setLedDriverModeAll(PCA963X_LEDPWM);
  #endif
  #ifdef BOARD_FOUR
    board_four.begin(PCA963X_MODE1_NONE, PCA963X_MODE2_TOTEMPOLE);
    board_four.setLedDriverModeAll(PCA963X_LEDPWM);
  #endif
  #ifdef BOARD_FIVE
    board_five.begin(PCA963X_MODE1_NONE, PCA963X_MODE2_TOTEMPOLE);
    board_five.setLedDriverModeAll(PCA963X_LEDPWM);
  #endif
  #ifdef BOARD_SIX
    board_six.begin(PCA963X_MODE1_NONE, PCA963X_MODE2_TOTEMPOLE);
    board_six.setLedDriverModeAll(PCA963X_LEDPWM);
  #endif
  //add more boards
  delay(100);
  boolean allBoardsConnected = 
  #ifdef BOARD_ONE 
    board_one.isConnected() &&
  #endif
  #ifdef BOARD_TWO
   board_two.isConnected() && 
  #endif 
  #ifdef BOARD_THREE
    board_three.isConnected() &&
  #endif
  #ifdef BOARD_FOUR
   board_four.isConnected() && 
  #endif
  #ifdef BOARD_FIVE
  board_five.isConnected() &&
  #endif
  #ifdef BOARD_SIX
   board_six.isConnected() &&
  #endif
  true;
  //set all the channels to 0 first
  for (uint8_t channel = 0; channel < 16; channel++) {
    #ifdef BOARD_ONE
      board_one.write1(channel, 0);
    #endif
    #ifdef BOARD_TWO
      board_two.write1(channel, 0);
    #endif
    #ifdef BOARD_THREE
      board_three.write1(channel, 0);
    #endif
    #ifdef BOARD_FOUR
      board_four.write1(channel, 0);
    #endif
    #ifdef BOARD_FIVE
      board_five.write1(channel, 0);
    #endif
    #ifdef BOARD_SIX
      board_six.write1(channel, 0);
    #endif
    
    delay(100);
  }
#ifdef SERIAL_DEBUG_PCA
  Serial.println("Done setting up PCA9635");
#endif
  //add more boards

#endif
  initializeNotes();
  delay(2000);           //wait for everything to stabilize first

#ifdef PCA_CONNECTED
  //now that we have set all the solenoids to low, we check if all of the boards are connected and set to low
  mySettings.setSolenoidState(allBoardsConnected);
#ifdef SERIAL_DEBUG_PCA
  Serial.print("All PCA boards connected state is: ");
  Serial.println(allBoardsConnected ? "TRUE" : "FALSE");
  Serial.print("setting solenoid to: ");
  Serial.println(allBoardsConnected ? "ON" : "OFF");
#endif
#endif
#ifdef PIANO_WEBSOCKET
  webPlayback::begin();
#endif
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
    board_six.write1(mySettings.BOARD_6_MAX_ID - midiId, pwm);
    return;
  }
#endif
#endif
}

#ifdef PIANO_WEBSOCKET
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
#endif

// Services input and runs due PWM steps on the Arduino loop. Also handles timed
// releases and changes to the actuator power state.
void loop() {
  // put your main code here, to run repeatedly:
#ifdef PIANO_WEBSOCKET
  webPlayback::poll(mySettings);
#else
  MIDI.read();
#endif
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
#ifdef PIANO_WEBSOCKET
      webPlayback::recordOutput(midiId, pwm, command->getRunAt());
#endif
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

#ifdef PIANO_WEBSOCKET
  webPlayback::finishFrame();
#endif
  //check to see if the solenoid state has changed, and update the state accordingly
  boolean solenoidState = mySettings.getSolenoidState();
  if (mySettings.getSolenoidLastState() != solenoidState) {
    digitalWrite(mySettings.SOLENOID_ON_PIN, solenoidState);
    Serial.print("Turning solenoid ");
    Serial.println(solenoidState ? "ON" : "OFF");
    mySettings.setSolenoidLastState(solenoidState);
  }
}
