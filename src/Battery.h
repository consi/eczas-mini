// Battery monitor: the cell voltage through the board's divider on IO4, as the
// ats-mini firmware reads it.
#pragma once

namespace battery {

void tick();     // call from the main loop; takes one reading every 2 s
float volts();
// Charge in quarters, 0 (below 25%) .. 3 (above 75%), with hysteresis.
int level();
// Running from USB: the load-sharing circuit then puts about 4.65 V (VBUS less
// a diode drop) on the monitor pin, so the cell's own level cannot be seen.
bool external();

} // namespace battery
