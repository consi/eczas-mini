#pragma once
#include <map>
#include <string>
extern std::map<std::string, int> g_prefs; // the simulator presets "rot", "lang", ...
struct Preferences {
  bool begin(const char *, bool) { return true; }
  void end() {}
  int getInt(const char *k, int def) { auto it = g_prefs.find(k); return it == g_prefs.end() ? def : it->second; }
  void putInt(const char *k, int v) { g_prefs[k] = v; }
  void putFloat(const char *, float) {} // src/Prefs.h has these; the UI stores only numbers
  void putBool(const char *, bool) {}
  void putString(const char *, const char *) {}
};
