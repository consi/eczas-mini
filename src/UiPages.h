// Pages and list rows of the UI by name. Shared with the host renderer
// (tools/uisim), which walks the screens by these names.
#pragma once

#include <stdint.h>

namespace ui {

enum Page : uint8_t { P_HOME, P_MENU, P_WIFI, P_SCAN, P_TEXT, P_NUM, P_SLIDER, P_IP, P_CONFIRM, P_INFO, P_ZONE, P_ALARMS, P_ALARM, P_TIME, P_LOC, P_LANG, P_THEME };

// Rows of the main menu, in list order (on screen a Back row comes first).
enum MRow : uint8_t { M_WIFI, M_ALARMS, M_ZONE, M_LANG, M_THEME, M_LOC, M_CAL, M_ROT, M_BL, M_VOL, M_INFO, M_RESTART, M_FLASH, M_COUNT };

// Rows the WiFi page can have; which of them it shows depends on the settings.
enum WRow : uint8_t { W_STATUS, W_NETWORK, W_PASSWORD, W_MODE, W_IP, W_MASK, W_GW, W_DNS, W_PSAVE, W_FORGET };

} // namespace ui
