// eczas-mini: e-Czas (225 kHz) time receiver for the ATS-Mini radio
// (ESP32-S3 + SI4732, "1-pin mod": LOUT -> IO11).
//
//   - demodulates e-CzasPL frames (see src/Demod.h, src/Frame.h)
//   - disciplines the clock (src/Discipline.h)
//   - NMEA 0183 + PPS on DCD over USB serial (src/SerialOut.h)
//   - NTP server on WiFi (src/NtpServer.h)
//   - status UI + knob settings (src/Ui.h)
//
// Serial is a clean NMEA stream once locked. Host commands (src/SerialOut.cpp):
// 's' prints a '#'-prefixed status line, "C<us>\n" sets the device calibration,
// "T<us>\n" the total receiver delay (calibration + propagation),
// "L<locator>\n" the Maidenhead locator, "D<ppm>\n" the crystal drift.
// Debug builds (make DEBUG=1) also take the UI remote control keys (src/Ui.h).
#include <Arduino.h>
#include "src/Board.h"
#include "src/Radio.h"
#include "src/Eczas.h"
#include "src/Discipline.h"
#include "src/SerialOut.h"
#include "src/WifiMgr.h"
#include "src/NtpServer.h"
#include "src/Ui.h"
#include "src/Battery.h"

bool radioOk = false;

void setup() {
  Serial.begin(115200); // USB CDC: baud is nominal
  delay(200);

  discipline::begin();
  serialout::begin();
  radioOk = radio::begin();
  eczas::begin();
  wifimgr::begin();
  ntpserver::begin();
  ui::begin();
}

void loop() {
  battery::tick();
  ui::tick();
  delay(5);
}
