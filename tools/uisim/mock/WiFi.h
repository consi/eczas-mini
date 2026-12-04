// Mock of the Arduino WiFi object for the UI simulator. It gives a fixed MAC address.
#pragma once
#include <string>
struct WiFiMock { std::string macAddress() { return "F4:12:FA:5B:9C:D8"; } };
extern WiFiMock WiFi;
