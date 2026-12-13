#include "Settings.h"

// Sets the upper duty-cycle bound for the velocity phase of future strikes.
void Settings::setMaxDPWM(uint8_t pwm){
  this->MAX_D_PWM = pwm;
}
// Sets the lower duty-cycle bound for the velocity phase of future strikes.
void Settings::setMinDPWM(uint8_t pwm){
  this->MIN_D_PWM = pwm;
}
// Returns the current upper bound used to map strike velocity to PWM.
uint8_t Settings::getMaxDPWM(){
  return this->MAX_D_PWM;
}
// Returns the current lower bound used to map strike velocity to PWM.
uint8_t Settings::getMinDPWM(){
  return this->MIN_D_PWM;
}
// Sets the shared volume percentage used by the velocity mapping.
void Settings::setVolumeScaler(uint8_t scaler){
  this->volumeScaler=scaler;
}
// Returns the shared volume percentage used for future notes.
uint8_t Settings::getVolumeScaler(){
  return this->volumeScaler;
}
// Returns the requested state of the actuator power supply.
boolean Settings::getSolenoidState(){
  return this->solenoidState;
}
// Records a request to change actuator power for the main loop to apply.
void Settings::setSolenoidState(boolean state){
  this->solenoidState = state;
}
// Returns the last applied actuator power state for change detection.
boolean Settings::getSolenoidLastState(){
  return this->solenoidLastState;
}
// Records the power state after the loop writes the enable pin.
void Settings::setSolenoidLastState(boolean state){
  this->solenoidLastState = state;
}
