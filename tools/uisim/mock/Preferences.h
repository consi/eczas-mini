// Mock of the ESP32 settings store for the UI simulator. It keeps integers in a map in memory.
#pragma once
#include <map>
#include <string>
extern std::map<std::string, int> g_prefs; // the simulator sets "rot", "lang", "theme" at start
struct Preferences {
  bool begin(const char *, bool) { return true; }
  void end() {}
  int getInt(const char *k, int def) { auto it = g_prefs.find(k); return it == g_prefs.end() ? def : it->second; }
  void putInt(const char *k, int v) { g_prefs[k] = v; }
  void putFloat(const char *, float) {} // src/Prefs.h calls these three; the simulator discards the values
  void putBool(const char *, bool) {}
  void putString(const char *, const char *) {}
};
