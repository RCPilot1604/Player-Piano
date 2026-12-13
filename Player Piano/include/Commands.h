#pragma once
#include <Arduino.h>
#include <stdint.h>
#ifndef COMMANDS_H
#define COMMANDS_H
// Stores one PWM step in a key's actuator waveform with its absolute deadline
// in local milliseconds.
class Commands{
  private:
    int pwm;
    uint64_t runAt;
  public:
    // Pairs the output duty cycle with the time when the loop should write it.
    Commands(int pwm, uint64_t runAt) : pwm(pwm), runAt(runAt) {}
    int getPwm();
    uint64_t getRunAt();
};
#endif
