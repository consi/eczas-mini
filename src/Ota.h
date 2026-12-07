// Firmware update over WiFi (ArduinoOTA, the protocol of espota.py and "make ota").
// The update service operates only while the WiFi station is connected and a password is set.
// The password is in NVS (flash storage for settings). The settings show it and change it
// (Connectivity, row "Update over WiFi"). The serial command "P<password>" sets it, and "P" alone
// switches the update off. An empty password switches the update off.
#pragma once

#include <stddef.h>

namespace ota {

constexpr int kMinLen = 8, kMaxLen = 32; // password length limits

void begin();                      // Loads the password. Call this one time at start.
void tick();                       // Starts and stops the service with the WiFi link, and serves it. Call this from the main loop.
const char *password();            // "" when the update is off. Main loop only (the UI).
// Saves the password ("" = off). The main loop then restarts the service with it. Any task can call it.
// Returns false, and changes nothing, if the length is not 8 to 32 or a character is not printable ASCII.
bool setPassword(const char *pw);
bool enabled();                    // true if a password is set
void suggest(char *out, size_t n); // Writes a random password of 12 characters, for the keyboard.
bool running();                    // true while the service listens for an update

} // namespace ota
