// Restart of the chip that the USB host sees.
//
// esp_restart() alone resets the chip so fast that the host does not see the USB device go away.
// The host then keeps the old connection: the serial port stays open but gets no data, until a
// program on the host closes and opens the port again. Thus first disconnect from USB, wait until
// the host has seen it, then restart.
#pragma once

namespace restart {

void now(); // does not return

} // namespace restart
