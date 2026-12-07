// Names of the pages and the list rows of the UI. Ui.cpp uses them. The host renderer
// (tools/uisim, a PC build of the UI) also uses them to go through the pages.
#pragma once

#include <stdint.h>

namespace ui {

// One name for each page: lists, editors and the home screen.
enum Page : uint8_t { P_HOME, P_MENU, P_CONN, P_SCAN, P_TEXT, P_NUM, P_SLIDER, P_IP, P_CONFIRM, P_INFO, P_ZONE, P_ALARMS, P_ALARM, P_TIME, P_LOC, P_LANG, P_THEME,
                      P_CHOICE, P_IP6, P_V4, P_V6, P_NTP, P_CLOCKS, P_SCREEN };

// Rows of the main menu, in list order. On the screen a Back row comes first.
enum MRow : uint8_t { M_CONN, M_ALARMS, M_ZONE, M_LANG, M_THEME, M_LOC, M_CAL, M_ROT, M_BL, M_VOL, M_INFO, M_RESTART, M_FLASH, M_COUNT };

// All rows of the connectivity page. The mode (off, Bluetooth, WiFi) and the settings
// select the rows that the page shows.
enum CRow : uint8_t { C_MODE, C_STATUS, C_NETWORK, C_PASSWORD, C_V4, C_V6, C_NTP, C_PSAVE, C_OTA, C_FORGET,
                      C_BT_SERVER, C_BT_SETTER, C_BT_INTERVAL, C_BT_NOW, C_BT_LAST };
// Rows of its sub-pages (IPv4, IPv6, NTP) and of the screen page. The address rows of IPv4
// show only with a static address.
enum V4Row : uint8_t { V4_MODE, V4_IP, V4_MASK, V4_GW, V4_DNS };
enum V6Row : uint8_t { V6_MODE, V6_ADDR };
enum NRow : uint8_t { N_UNICAST, N_BROADCAST, N_MULTICAST, N_INTERVAL, N_COUNT };
enum SRow : uint8_t { SC_BRIGHT, SC_SLEEP, SC_COUNT };

} // namespace ui
