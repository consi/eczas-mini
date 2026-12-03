// Host stand-in for the Arduino core: just what src/Ui.cpp touches.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <string>

#define PROGMEM
#define DRAM_ATTR
#define IRAM_ATTR
#define LOW 0
#define HIGH 1
#define INPUT_PULLUP 5
#define CHANGE 3
#define pgm_read_byte(p) (*(const uint8_t *)(p))
#define pgm_read_word(p) (*(const uint16_t *)(p))

uint32_t millis();
void delay(uint32_t ms);
inline int digitalRead(int) { return HIGH; }
inline void pinMode(int, int) {}
inline int digitalPinToInterrupt(int p) { return p; }
inline void attachInterrupt(int, void (*)(), int) {}
inline void ledcAttach(int, int, int) {}
inline void ledcWrite(int, int) {}

struct SerialMock {
  void printf(const char *, ...) {}
  void print(const char *) {}
  size_t write(const uint8_t *, size_t n) { return n; }
  void flush() {}
};
extern SerialMock Serial;

struct EspMock {
  void restart() {}
  uint32_t getFreeHeap() { return 187 * 1024; }
  uint32_t getFreePsram() { return 7890 * 1024; }
};
extern EspMock ESP;
