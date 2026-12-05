#include "Commands.h"

// Returns the duty cycle to write when this step becomes due.
int Commands::getPwm(){
  return this->pwm;
}
// Returns the step's deadline in local milliseconds.
uint64_t Commands::getRunAt(){
  return this->runAt;
}
