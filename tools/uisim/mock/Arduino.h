// Mock (fake part) of the Arduino core for the UI simulator on the PC.
// It has only the parts that src/Ui.cpp uses. The pins and the timers do nothing.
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

// tools/uisim/sim.cpp supplies the simulated time.
uint32_t millis();
void delay(uint32_t ms);
inline int digitalRead(int) { return HIGH; }
inline void pinMode(int, int) {}
inline int digitalPinToInterrupt(int p) { return p; }
inline void attachInterrupt(int, void (*)(), int) {}
inline void ledcAttach(int, int, int) {}
inline void ledcWrite(int, int) {}

// The serial port: it discards all output.
struct SerialMock {
  void printf(const char *, ...) {}
  void print(const char *) {}
  size_t write(const uint8_t *, size_t n) { return n; }
  void flush() {}
};
extern SerialMock Serial;

// The chip: fixed memory numbers in bytes for the status page.
struct EspMock {
  void restart() {}
  uint32_t getFreeHeap() { return 187 * 1024; }
  uint32_t getFreePsram() { return 7890 * 1024; }
};
extern EspMock ESP;
