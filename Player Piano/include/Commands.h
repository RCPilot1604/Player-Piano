#pragma once
#include <Arduino.h>
#include <stdint.h>
#ifndef COMMANDS_H
#define COMMANDS_H
class Commands{
  private:
    int pwm;
    uint64_t runAt;
  public:
    Commands(int pwm, uint64_t runAt) : pwm(pwm), runAt(runAt) {}
    int getPwm();
    uint64_t getRunAt();
};
#endif
