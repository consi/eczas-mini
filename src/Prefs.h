// Settings in flash memory (NVS: the key-value storage of the ESP32).
// All modules keep their keys in the one namespace named here.
#pragma once

#include <Preferences.h>

namespace prefs {

constexpr const char *kNamespace = "eczas";

// Opens the namespace. Use this to read, or to write many keys together:
//   Preferences p; if (prefs::open(p)) { ...; p.end(); }
inline bool open(Preferences &p, bool readOnly = true) { return p.begin(kNamespace, readOnly); }

// Each function writes one key and closes the namespace.
inline void putInt(const char *key, int32_t v) { Preferences p; if (open(p, false)) { p.putInt(key, v); p.end(); } }
inline void putFloat(const char *key, float v) { Preferences p; if (open(p, false)) { p.putFloat(key, v); p.end(); } }
inline void putBool(const char *key, bool v) { Preferences p; if (open(p, false)) { p.putBool(key, v); p.end(); } }
inline void putString(const char *key, const char *v) { Preferences p; if (open(p, false)) { p.putString(key, v); p.end(); } }

} // namespace prefs
