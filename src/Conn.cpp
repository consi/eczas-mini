// Selects the radio link in use (none, Bluetooth or WiFi) and keeps the selection in NVS.
#include "Conn.h"
#include "Ble.h"
#include "Prefs.h"
#include "WifiMgr.h"

namespace conn {
namespace {

Mode cur = Mode::Wifi;

// Starts (on = true) or stops (on = false) the link of mode m. Mode Off has no link.
void apply(Mode m, bool on) {
  if (m == Mode::Wifi) { if (on) wifimgr::start(); else wifimgr::stop(); }
  else if (m == Mode::Bluetooth) { if (on) ble::start(); else ble::stop(); }
}

} // namespace

void begin() {
  Preferences p;
  int m = (int)Mode::Wifi; // WiFi is the default when NVS has no saved mode.
  if (prefs::open(p)) { m = p.getInt("conn", m); p.end(); }
  cur = m >= 0 && m < (int)Mode::kCount ? (Mode)m : Mode::Wifi; // An invalid saved value gives WiFi.
  // Prepare the two links, then start only the selected link.
  wifimgr::begin();
  ble::begin();
  apply(cur, true);
}

Mode mode() { return cur; }

void setMode(Mode m) {
  if (m == cur) return;
  apply(cur, false);
  cur = m;
  prefs::putInt("conn", (int)m);
  apply(cur, true);
}

} // namespace conn
