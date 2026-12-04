// Battery monitor. It reads the cell voltage through the resistor divider on pin IO4,
// as the ats-mini firmware does.
#pragma once

namespace battery {

void tick();     // Call this from the main loop. It takes one reading each 2 s.
float volts();
// Returns the charge in quarters: 0 (below 25%) .. 3 (above 75%).
// Hysteresis prevents fast changes between two levels.
int level();
// Returns true when USB supplies the power. The monitor pin then shows about 4.65 V
// (VBUS minus a diode drop), so the cell voltage is not visible.
bool external();

} // namespace battery
