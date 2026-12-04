// Mock of the ESP32 timer for the UI simulator. tools/uisim/sim.cpp supplies the time in us.
#pragma once
#include <stdint.h>
int64_t esp_timer_get_time();
