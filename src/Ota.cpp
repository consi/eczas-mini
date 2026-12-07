// Firmware update over WiFi. See Ota.h.
//
// The new firmware goes into the second application partition (partition scheme app3M_fat9M_16MB).
// The bootloader starts it after the reboot. If the transfer stops or the image is not correct,
// the running firmware stays in use.
//
// ArduinoOTA.handle() receives the whole image in one call. During that time (about 30 s) the
// main loop, thus the display and the knob, do not run. The time output, the NTP server and the
// receiver run in their own tasks and continue. The flash writes can delay them a little.
//
// No serial output here: the time task owns the serial port, and text from this task
// could break an NMEA sentence.
#include "Ota.h"
#include "Prefs.h"
#include "Restart.h"
#include "WifiMgr.h"

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <esp_random.h>
#include <stdio.h>
#include <string.h>

namespace ota {
namespace {
char pw[kMaxLen + 1] = {0};
bool started = false;
volatile bool done = false; // an update is complete: restart after handle() returns
// setPassword() can run in another task (the serial command 'P' runs in the time task).
// It leaves the new password here, and tick() in the main loop applies it.
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
char pending[kMaxLen + 1];
volatile bool hasPending = false;

void stopService() {
  if (!started) return;
  ArduinoOTA.end();
  started = false;
}
} // namespace

void begin() {
  Preferences p;
  if (prefs::open(p)) { p.getString("otapw", pw, sizeof(pw)); p.end(); }
  if (strlen(pw) < (size_t)kMinLen) pw[0] = 0; // a short saved value counts as off
}

void tick() {
  if (hasPending) {
    taskENTER_CRITICAL(&mux);
    memcpy(pw, pending, sizeof(pw));
    hasPending = false;
    taskEXIT_CRITICAL(&mux);
    stopService(); // starts again below with the new password
  }
  bool want = pw[0] && wifimgr::state() == wifimgr::State::Connected;
  if (want && !started) {
    ArduinoOTA.setHostname("eczas-mini");
    ArduinoOTA.setPassword(pw); // the library keeps only its SHA-256 hash
    ArduinoOTA.setMdnsEnabled(true);
    // The library restarts with esp_restart(), which the USB host does not see (Restart.h).
    // Thus restart here, after handle() has sent the reply to the computer.
    ArduinoOTA.setRebootOnSuccess(false);
    ArduinoOTA.onEnd([]() { done = true; });
    ArduinoOTA.begin();
    started = true;
  } else if (!want) stopService();
  if (started) ArduinoOTA.handle();
  if (done) {
    delay(100); // let the reply leave
    restart::now();
  }
}

const char *password() { return hasPending ? pending : pw; }

bool setPassword(const char *s) {
  size_t len = strlen(s);
  if (len && (len < (size_t)kMinLen || len > (size_t)kMaxLen)) return false;
  for (size_t i = 0; i < len; i++) if (s[i] < 0x20 || s[i] > 0x7E) return false; // printable ASCII only
  prefs::putString("otapw", s);
  taskENTER_CRITICAL(&mux);
  memcpy(pending, s, len + 1);
  hasPending = true;
  taskEXIT_CRITICAL(&mux);
  return true;
}

bool enabled() {
  return hasPending ? pending[0] != 0 : pw[0] != 0;
}

void suggest(char *out, size_t n) {
  // No characters that look alike (0/O, 1/l/I), so the password is easy to copy from the screen.
  static const char kChars[] = "abcdefghijkmnpqrstuvwxyzABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  size_t len = n - 1 < 12 ? n - 1 : 12;
  for (size_t i = 0; i < len; i++) out[i] = kChars[esp_random() % (sizeof(kChars) - 1)];
  out[len] = 0;
}

bool running() { return started; }

} // namespace ota
