// Astronomy for the panels of the home screen: the sun, the moon, the calendar and the sidereal time.
// This file has no hardware calls. Thus the host test (tools/eczas_test.cpp) can check it.
//
// The formulas are the low-precision ones of the Astronomical Almanac and of Meeus,
// "Astronomical Algorithms". The sun is correct to about 0.01 degree, the moon to about 0.3 degree.
// Thus the rise and set times are correct to about 1 minute (sun) and a few minutes (moon).
// All times are UTC seconds since 1970. Angles are in degrees unless a name says otherwise.
#pragma once

#include <math.h>
#include <stdint.h>

namespace astro {

constexpr double kRad = M_PI / 180.0;
constexpr double kSynodicDays = 29.530589; // mean time from one new moon to the next

// Returns `a` in the range 0 to 360.
inline double norm360(double a) {
  a = fmod(a, 360.0);
  return a < 0 ? a + 360.0 : a;
}

// Julian date: the number of days since noon UTC on 1 January 4713 BC. Astronomers use it as a time scale.
inline double julian(double utc) { return utc / 86400.0 + 2440587.5; }

// Greenwich mean sidereal time (GMST) in degrees (Meeus 12.4).
// Sidereal time is the right ascension that crosses the meridian now. A telescope uses it
// to find the hour angle of a star: hour angle = local sidereal time - right ascension.
inline double gmst(double utc) {
  double d = julian(utc) - 2451545.0, t = d / 36525.0;
  return norm360(280.46061837 + 360.98564736629 * d + t * t * (0.000387933 - t / 38710000.0));
}

// Local sidereal time in degrees for the east longitude `lon`.
inline double lst(double utc, double lon) { return norm360(gmst(utc) + lon); }

// A position on the sky: right ascension and declination, and the ecliptic longitude.
struct Sky {
  double ra, dec;  // equatorial coordinates
  double lon;      // ecliptic longitude: the angle along the path of the sun
  double distKm;   // distance from the centre of the earth (moon only)
};

// Converts ecliptic coordinates (longitude, latitude) to right ascension and declination.
inline void toEquatorial(double d, double lam, double beta, Sky &s) {
  double eps = (23.439 - 0.0000004 * d) * kRad; // tilt of the earth axis
  double l = lam * kRad, b = beta * kRad;
  s.ra = norm360(atan2(sin(l) * cos(eps) - tan(b) * sin(eps), cos(l)) / kRad);
  s.dec = asin(sin(b) * cos(eps) + cos(b) * sin(eps) * sin(l)) / kRad;
  s.lon = norm360(lam);
}

// The position of the sun (Astronomical Almanac, low precision).
inline Sky sun(double utc) {
  double d = julian(utc) - 2451545.0;
  double g = norm360(357.528 + 0.9856003 * d) * kRad;        // mean anomaly
  double lam = 280.460 + 0.9856474 * d + 1.915 * sin(g) + 0.020 * sin(2 * g);
  Sky s;
  toEquatorial(d, lam, 0.0, s);
  s.distKm = 149597870.7;
  return s;
}

// The position of the moon (Astronomical Almanac, low precision: the six largest terms).
inline Sky moon(double utc) {
  double d = julian(utc) - 2451545.0, t = d / 36525.0;
  auto sn = [](double a) { return sin(a * kRad); };
  auto cs = [](double a) { return cos(a * kRad); };
  double lam = 218.32 + 481267.881 * t + 6.29 * sn(135.0 + 477198.87 * t) - 1.27 * sn(259.3 - 413335.36 * t) +
               0.66 * sn(235.7 + 890534.22 * t) + 0.21 * sn(269.9 + 954397.74 * t) -
               0.19 * sn(357.5 + 35999.05 * t) - 0.11 * sn(186.5 + 966404.03 * t);
  double beta = 5.13 * sn(93.3 + 483202.02 * t) + 0.28 * sn(228.2 + 960400.89 * t) -
                0.28 * sn(318.3 + 6003.15 * t) - 0.17 * sn(217.6 - 407332.21 * t);
  // Horizontal parallax: the angle that the earth radius has, seen from the moon. It gives the distance.
  double par = 0.9508 + 0.0518 * cs(135.0 + 477198.87 * t) + 0.0095 * cs(259.3 - 413335.36 * t) +
               0.0078 * cs(235.7 + 890534.22 * t) + 0.0028 * cs(269.9 + 954397.74 * t);
  Sky s;
  toEquatorial(d, lam, beta, s);
  s.distKm = 6378.14 / sin(par * kRad);
  return s;
}

// The altitude (angle above the horizon) of a sky position, seen from `lat`, `lon` at `utc`.
inline double altitude(const Sky &s, double utc, double lat, double lon) {
  double h = (lst(utc, lon) - s.ra) * kRad; // hour angle
  double la = lat * kRad, de = s.dec * kRad;
  return asin(sin(la) * sin(de) + cos(la) * cos(de) * cos(h)) / kRad;
}

// The altitude of the top edge of the body, corrected for the bending of light in the air.
// A rise or a set is the moment when this value is 0. `isMoon` selects the body.
inline double edgeAltitude(bool isMoon, double utc, double lat, double lon) {
  if (!isMoon) return altitude(sun(utc), utc, lat, lon) + 0.833; // 0.833: refraction and the sun radius
  Sky m = moon(utc);
  // Meeus 15: the parallax lowers the moon; refraction and the radius raise it.
  double par = asin(6378.14 / m.distKm) / kRad;
  return altitude(m, utc, lat, lon) - 0.7275 * par + 0.5667;
}

// The rise and the set of one body in one interval of time.
struct RiseSet {
  double rise = 0, set = 0; // UTC; 0 = no such event in the interval
  bool alwaysUp = false;    // no event and the body is above the horizon all the time
  bool alwaysDown = false;  // no event and the body is below the horizon all the time
};

// Finds the first rise and the first set between `from` and `to` (normally one local day).
// It examines the altitude each 10 minutes. At each change of sign it halves the interval down to 1 s.
inline RiseSet riseSet(bool isMoon, double from, double to, double lat, double lon) {
  RiseSet r;
  const double step = 600;
  double t0 = from, a0 = edgeAltitude(isMoon, t0, lat, lon);
  bool sawUp = a0 > 0, sawDown = a0 <= 0;
  while (t0 < to) {
    double t1 = t0 + step > to ? to : t0 + step;
    double a1 = edgeAltitude(isMoon, t1, lat, lon);
    if (a1 > 0) sawUp = true; else sawDown = true;
    if ((a0 <= 0) != (a1 <= 0)) {
      double lo = t0, hi = t1, alo = a0;
      while (hi - lo > 1) {
        double mid = (lo + hi) / 2, am = edgeAltitude(isMoon, mid, lat, lon);
        if ((am <= 0) == (alo <= 0)) { lo = mid; alo = am; } else hi = mid;
      }
      if (a0 <= 0 && !r.rise) r.rise = hi;
      if (a0 > 0 && !r.set) r.set = hi;
    }
    t0 = t1;
    a0 = a1;
  }
  r.alwaysUp = !r.rise && !r.set && sawUp && !sawDown;
  r.alwaysDown = !r.rise && !r.set && sawDown && !sawUp;
  return r;
}

// The angle from the sun to the moon along the ecliptic: 0 = new moon, 90 = first quarter,
// 180 = full moon, 270 = last quarter.
inline double elongation(double utc) { return norm360(moon(utc).lon - sun(utc).lon); }

// The part of the moon disc that the sun lights, 0 to 1.
inline double illumination(double elong) { return (1.0 - cos(elong * kRad)) / 2.0; }

// The age of the moon in days: the time since the last new moon (from the mean motion).
inline double ageDays(double elong) { return elong / 360.0 * kSynodicDays; }

// The name of the phase: 0 new moon, 1 waxing crescent, 2 first quarter, 3 waxing gibbous,
// 4 full moon, 5 waning gibbous, 6 last quarter, 7 waning crescent.
// The four main phases have a band of +-6 degrees (about half a day).
inline int phaseIndex(double elong) {
  for (int i = 0; i < 4; i++) {
    double diff = fabs(norm360(elong - i * 90.0 + 180.0) - 180.0);
    if (diff <= 6.0) return i * 2;
  }
  return 1 + 2 * (int)(elong / 90.0);
}

// Finds the next moment after `from` when the elongation is `target` (0 = new moon, 180 = full moon).
// It examines the elongation each 6 hours, then halves the interval down to 1 s.
inline double nextPhase(double from, double target) {
  auto off = [&](double t) { return norm360(elongation(t) - target + 180.0) - 180.0; }; // -180..180
  double t0 = from, o0 = off(t0);
  for (int i = 0; i < 4 * 31; i++) {
    double t1 = t0 + 6 * 3600, o1 = off(t1);
    if (o0 < 0 && o1 >= 0 && o1 - o0 < 90) { // a crossing, not the jump from +180 to -180
      double lo = t0, hi = t1;
      while (hi - lo > 1) {
        double mid = (lo + hi) / 2;
        if (off(mid) < 0) lo = mid; else hi = mid;
      }
      return hi;
    }
    t0 = t1;
    o0 = o1;
  }
  return 0;
}

// ---- calendar ----
inline bool leapYear(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
inline int daysInYear(int y) { return leapYear(y) ? 366 : 365; }

// The ISO 8601 week number (1 to 53). Weeks start on Monday. Week 1 has the first Thursday of the year.
// `yday`: day of the year, 0 = 1 January. `wday`: 0 = Sunday .. 6 = Saturday. `year`: for example 2026.
inline int isoWeek(int year, int yday, int wday) {
  int mon0 = (wday + 6) % 7;                      // 0 = Monday
  int week = (yday - mon0 + 10) / 7;              // the formula of ISO 8601 with a day number from 1
  auto weeksIn = [](int y) {                      // 53 if 1 January is a Thursday, or a Wednesday in a leap year
    int jan1 = (int)((y - 1) * 365L + (y - 1) / 4 - (y - 1) / 100 + (y - 1) / 400 + 1) % 7; // 0 = Sunday
    return jan1 == 4 || (jan1 == 3 && leapYear(y)) ? 53 : 52;
  };
  if (week < 1) return weeksIn(year - 1);
  if (week > weeksIn(year)) return 1;
  return week;
}

} // namespace astro
