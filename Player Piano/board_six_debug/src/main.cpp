#include <Arduino.h>
#include <Wire.h>
#include <PCA9635.h>

// Run this sketch on the populated controller ESP32, not on BOARD_SIX.
// BOARD_SIX has no ESP32; its PCA9635 responds at 0x45 on the shared bus.
constexpr uint8_t POWER_PIN = 25;
constexpr uint8_t FIRST_ADDRESS = 0x40;
constexpr uint8_t BOARD_COUNT = 6;

PCA9635 board0(0x40), board1(0x41), board2(0x42);
PCA9635 board3(0x43), board4(0x44), board5(0x45);
PCA9635 *boards[BOARD_COUNT] = {
  &board0, &board1, &board2, &board3, &board4, &board5
};

void fail(const char *step, uint8_t address, int channel = -1) {
  digitalWrite(POWER_PIN, LOW);
  if (channel < 0) Serial.printf("FAIL,%s,0x%02X\n", step, address);
  else Serial.printf("FAIL,%s,0x%02X,%d\n", step, address, channel);
  while (true) delay(1000);
}

void setup() {
  digitalWrite(POWER_PIN, LOW);
  pinMode(POWER_PIN, OUTPUT);
  Serial.begin(115200);
  delay(1000);
  Wire.begin(21, 22);

  uint8_t zero[16] = {};
  for (uint8_t i = 0; i < BOARD_COUNT; ++i) {
    const uint8_t address = FIRST_ADDRESS + i;
    PCA9635 &board = *boards[i];
    if (board.configure(PCA963X_MODE1_NONE, PCA963X_MODE2_TOTEMPOLE) != PCA963X_OK)
      fail("configure", address);
    for (uint8_t reg = 0; reg < 4; ++reg) {
      if (board.writeLedOut(reg, 0xAA) != PCA963X_OK)
        fail("LEDOUT", address, reg);
    }
    if (board.writeN(0, zero, sizeof(zero)) != PCA963X_OK)
      fail("clear", address);
    Serial.printf("READY,0x%02X\n", address);
  }

  // All boards are configured and off before the shared actuator supply starts.
  digitalWrite(POWER_PIN, HIGH);
  Serial.println("POWER,ON");
}

void loop() {
  for (uint8_t channel = 0; channel < 16; ++channel) {
    Serial.printf("ON,0x45,%u\n", channel);
    if (board5.write1(channel, 255) != PCA963X_OK) fail("surge", 0x45, channel);
    delay(10);
    if (board5.write1(channel, 127) != PCA963X_OK) fail("hold", 0x45, channel);
    delay(200);
    if (board5.write1(channel, 0) != PCA963X_OK) fail("off", 0x45, channel);
    Serial.printf("OFF,0x45,%u\n", channel);
    delay(700);
  }
  Serial.println("SWEEP,DONE");
  delay(5000);
}
