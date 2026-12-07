// eczas-mini: receiver of the e-Czas time signal (225 kHz) for the ats-mini radio.
// The ats-mini has an ESP32-S3 and an SI4732 radio chip. It needs the "1-pin mod":
// a wire from SI4732 LOUT (audio output) to IO11. This file starts all the modules.
//
//   - It decodes e-CzasPL frames (src/Demod.h, src/Frame.h).
//   - It disciplines the clock: it adjusts the clock to the received time (src/Discipline.h).
//   - It sends NMEA 0183 and PPS (one pulse each second, on DCD) on USB serial (src/SerialOut.h).
//   - It runs an NTP server on WiFi, for IPv4 and IPv6 (src/NtpServer.h).
//   - It runs the Bluetooth LE Current Time Service (src/Ble.h).
//   - It shows a status UI and takes settings from the knob (src/Ui.h).
//   - It takes firmware updates over WiFi (src/Ota.h).
//
// When the clock is locked, the serial port sends only NMEA text. Host commands (src/SerialOut.cpp),
// only at the start of a line:
// 's' prints a status line that starts with '#'. "C<us>\n" sets the device calibration.
// "T<us>\n" sets the total receiver delay (calibration + propagation).
// "L<locator>\n" sets the Maidenhead locator. "D<ppm>\n" sets the crystal drift.
// Debug builds (make DEBUG=1) also accept the keys that control the UI (src/Ui.h).
#include <Arduino.h>
#include "src/Board.h"
#include "src/Radio.h"
#include "src/Eczas.h"
#include "src/Discipline.h"
#include "src/SerialOut.h"
#include "src/Conn.h"
#include "src/NtpServer.h"
#include "src/Ui.h"
#include "src/Battery.h"
#include "src/Ota.h"

bool radioOk = false; // true when the SI4732 started correctly; the status line shows it

// Start each module one time. The order is: clock, serial output, radio, decoder, network, UI.
void setup() {
  Serial.begin(115200); // USB CDC ignores the baud rate
  delay(200);

  discipline::begin();
  serialout::begin();
  radioOk = radio::begin();
  eczas::begin();
  conn::begin();
  ntpserver::begin();
  ota::begin();
  ui::begin();
}

// Main loop: read the battery, update the UI and serve the firmware update.
void loop() {
  battery::tick();
  ui::tick();
  ota::tick(); // firmware update over WiFi; a running update blocks here until it ends
  delay(ui::asleep() ? 25 : 10); // An interrupt reads the knob, thus a slow loop loses no input.
}
