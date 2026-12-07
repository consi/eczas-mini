// Restart of the chip that the USB host sees. See Restart.h.
#include "Restart.h"

#include <Arduino.h>
#include <esp_system.h>

extern "C" bool tud_disconnect(void); // TinyUSB: remove the pull-up, the host sees a detach

namespace restart {

void now() {
  tud_disconnect();
  delay(200); // the host needs some milliseconds to see the detach
  esp_restart();
}

} // namespace restart
