// Mock of the USB restart call for the UI simulator. The call does nothing.
#pragma once
enum { RESTART_BOOTLOADER = 1 };
inline void usb_persist_restart(int) {}
