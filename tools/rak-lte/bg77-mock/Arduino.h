#pragma once
#include <stdint.h>
#include <stddef.h>
#define OUTPUT 1
#define INPUT_PULLUP 2
#define HIGH 1
#define LOW 0
#define FALLING 3
#define WB_IO1 17
#define WB_IO2 34
#define WB_I2C2_SDA 24
#define PIN_SERIAL1_RX 15
#define PIN_SERIAL1_TX 16
uint32_t millis();
void pinMode(int, int);
void digitalWrite(int, int);
void attachInterrupt(int, void (*)(), int);
void detachInterrupt(int);
#define digitalPinToInterrupt(p) (p)
#define digitalPinToPinName(p) (p)
void nrf_gpio_cfg_default(int);
struct FakeSerial {
  void setPins(int, int) {}
  void begin(int) {}
  void end() {}
  void print(const char*);
  void print(char) {}
  void write(const uint8_t*, size_t);
  int available();
  int read();
};
extern FakeSerial Serial1;
