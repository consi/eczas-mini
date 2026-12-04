// Screen UI of the ats-mini: the status display and the settings. The knob controls it.
// Home screen: large clock in the selected time zone, sync state, signal quality and
// reception history. It is landscape (320x170) or portrait, as the rotation setting says.
// Settings (press the knob): connectivity (off, Bluetooth, or WiFi with IPv4, IPv6 and NTP),
// alarms, time zone, language, colours, receiver delay, ADC level, screen, status pages.
// On each page: turn = move / change, press = select, hold = back.
#pragma once

namespace ui {

void begin(); // call one time at start
void tick(); // call from loop(); it draws only when something changed
bool asleep(); // true while the screen is off (screen sleep): the loop can then run slower

#ifdef ECZAS_DEBUG
// Remote control for debug builds (make DEBUG=1). tools/remote.py uses it. Commands:
// '+' / '-' one detent (knob step) clockwise / counter-clockwise, 'e' press, 'h' hold,
// 'p' screenshot (the line "#SHOT w h", then w*h RGB565 big-endian pixels),
// 'a' start the alarm sound test.
void remote(char c);
#endif

} // namespace ui
