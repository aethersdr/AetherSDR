// satcore: satellite pass and Doppler maths with no outside service.
//
// Plain C++17, no Qt, no exceptions, no heap. Times are Unix seconds (UTC) as
// double.
//
// The orbit model is SGP4 for orbits under 225 minutes, which is every
// low-orbit amateur satellite. Longer orbits (AO-10, AO-40, geostationary)
// need the deep-space model, which is not here: initOrbit() refuses them.
#pragma once

namespace satcore {

struct Vec3 { double x, y, z; };

// One satellite's mean elements, as a two-line set gives them.
struct Elements {
    char name[25];
    int catalog;
    double epochUnix;      // UTC seconds
    double bstar;          // 1/earth radii
    double inclRad;
    double raanRad;
    double ecc;
    double argpRad;
    double meanAnomRad;
    double meanMotionRadMin;   // "Kozai" mean motion, as published
};

enum class Fault {
    None,
    BadLine,        // wrong length, wrong line number or a field that is not a number
    BadChecksum,
    CatalogMismatch,
    DeepSpace,      // period of 225 minutes or more
    BadElements,    // eccentricity or mean motion out of range
    Decayed,        // the model put the satellite inside the earth
};

// name may be null. Lines need not be null-terminated beyond 69 characters.
Fault parseTle(const char* name, const char* line1, const char* line2, Elements& out);

// The same from plain fields, for element sets that do not come as two lines
// (OMM in JSON, CSV or XML: needed for catalog numbers over 99999). Angles in
// degrees, mean motion in revolutions a day, as those formats give them.
Fault fromFields(const char* name, int catalog, double epochUnix, double meanMotionRevDay,
                 double ecc, double inclDeg, double raanDeg, double argpDeg,
                 double meanAnomDeg, double bstar, Elements& out);

// Everything SGP4 works out once per satellite.
struct Orbit {
    Elements el;
    bool simple;
    double no, ao, con41, con42, x1mth2, x7thm1;
    double cc1, cc4, cc5, d2, d3, d4, t2cof, t3cof, t4cof, t5cof;
    double mdot, argpdot, nodedot, nodecf, omgcof, xmcof, xlcof, aycof;
    double eta, delmo, sinmao;
};

Fault initOrbit(const Elements& el, Orbit& out);

// Position (km) and velocity (km/s) in the TEME frame SGP4 works in.
Fault propagate(const Orbit& orbit, double unixTime, Vec3& posKm, Vec3& velKmS);

struct Station {
    double latDeg;     // north positive
    double lonDeg;     // east positive
    double altM;
};

struct Look {
    double azDeg;          // 0 north, 90 east
    double elDeg;
    double rangeKm;
    double rangeRateKmS;   // positive when going away
};

Fault look(const Orbit& orbit, const Station& station, double unixTime, Look& out);

// What a receiver must be tuned to, to hear a satellite sending on restHz.
double downlinkHz(double restHz, double rangeRateKmS);
// What a transmitter must send, for the satellite to hear restHz.
double uplinkHz(double restHz, double rangeRateKmS);

struct Pass {
    double aosUnix, tcaUnix, losUnix;
    double aosAzDeg, losAzDeg, peakAzDeg, peakElDeg;
    bool inProgress;       // already above the limit at fromUnix: aos is BEFORE fromUnix
};

// The first pass that reaches minElDeg and ends after fromUnix, looking no
// further ahead than searchHours (at most kMaxSearchHours). Returns false if
// there is none, or if a time, the limit or the hours is not a finite number.
constexpr double kMaxSearchHours = 240.0;
bool nextPass(const Orbit& orbit, const Station& station, double fromUnix,
              double minElDeg, double searchHours, Pass& out);

} // namespace satcore
