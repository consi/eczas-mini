// Screen UI: status display + knob-driven settings.
// Home: big clock (UTC or the chosen time zone), sync badge, signal quality and
// reception history; landscape 320x170 or portrait, by the rotation setting.
// Settings (knob press): WiFi scan + on-screen keyboard, DHCP / static IP,
// alarms, time zone, receiver delay, ADC level, backlight, status pages.
// Everywhere: turn = move / change, press = select, hold = back.
#pragma once

namespace ui {

void begin();
void tick(); // call from loop(); internally rate-limits

#ifdef ECZAS_DEBUG
// Debug builds (make DEBUG=1), used by tools/remote.py: '+' / '-' one detent
// clockwise / counter-clockwise, 'e' press, 'h' hold, 'p' screenshot ("#SHOT w h"
// line, then w*h RGB565 big-endian pixels), 'a' start the alarm sound test.
void remote(char c);
#endif

} // namespace ui
