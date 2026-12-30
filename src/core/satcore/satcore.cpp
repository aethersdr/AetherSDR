// See satcore.h. The SGP4 here is a port of the near-earth part of the
// reference C++ code (sgp4init, sgp4) that accompanies Vallado, Crawford,
// Hujsak and Kelso, "Revisiting Spacetrack Report #3", AIAA 2006-6753,
// https://celestrak.org/publications/AIAA/2006-6753/ . It keeps that code's
// names and constants (WGS-72, which is what two-line elements are fitted
// to). The element reading, look angles, Doppler and pass search are
// AetherSDR's. See THIRD_PARTY_LICENSES.
#include "satcore.h"

#include <cmath>
#include <cstring>

namespace satcore {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kDeg = kPi / 180.0;

// WGS-72, for the orbit model.
constexpr double kMu = 398600.8;
constexpr double kRe = 6378.135;
constexpr double kJ2 = 0.001082616;
constexpr double kJ3 = -0.00000253881;
constexpr double kJ4 = -0.00000165597;
constexpr double kJ3oJ2 = kJ3 / kJ2;
const double kXke = 60.0 / std::sqrt(kRe * kRe * kRe / kMu);
const double kVkmPerSec = kRe * kXke / 60.0;

// WGS-84, for the station.
constexpr double kReWgs84 = 6378.137;
constexpr double kFlat = 1.0 / 298.257223563;
constexpr double kEarthRotRadS = 7.292115146706979e-5;
constexpr double kLightKmS = 299792.458;

double julian(double unixTime) { return unixTime / 86400.0 + 2440587.5; }

// Greenwich mean sidereal time, radians (IAU-82, as SGP4 users pair with TEME).
double gmst(double unixTime)
{
    const double tut1 = (julian(unixTime) - 2451545.0) / 36525.0;
    double s = -6.2e-6 * tut1 * tut1 * tut1 + 0.093104 * tut1 * tut1
               + (876600.0 * 3600.0 + 8640184.812866) * tut1 + 67310.54841;
    s = std::fmod(s * kDeg / 240.0, kTwoPi);
    if (s < 0.0) { s += kTwoPi; }
    return s;
}

bool digitsOnly(const char* s, int from, int to)
{
    for (int i = from; i < to; ++i) {
        if (s[i] != ' ' && (s[i] < '0' || s[i] > '9')) { return false; }
    }
    return true;
}

// Columns are 1-based and inclusive, as the format is documented.
bool number(const char* line, int first, int last, double& out)
{
    char buf[24];
    int n = 0;
    bool any = false;
    for (int i = first - 1; i < last; ++i) {
        const char c = line[i];
        if (c == ' ') { continue; }
        if (!((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+')) { return false; }
        if (c >= '0' && c <= '9') { any = true; }
        buf[n++] = c;
    }
    if (!any) { return false; }
    buf[n] = 0;
    double value = 0.0, scale = 1.0;
    bool neg = false, frac = false;
    for (int i = 0; i < n; ++i) {
        const char c = buf[i];
        if (c == '-' || c == '+') {
            if (i != 0) { return false; }
            neg = (c == '-');
        } else if (c == '.') {
            if (frac) { return false; }
            frac = true;
        } else if (frac) {
            scale /= 10.0;
            value += (c - '0') * scale;
        } else {
            value = value * 10.0 + (c - '0');
        }
    }
    out = neg ? -value : value;
    return true;
}

// The " 12345-3" form: an assumed leading decimal point and a power of ten.
bool implied(const char* line, int first, int last, double& out)
{
    double mant = 0.0, exp = 0.0;
    if (!number(line, first, last - 2, mant) || !number(line, last - 1, last, exp)) {
        return false;
    }
    out = mant * 1.0e-5 * std::pow(10.0, exp);
    return true;
}

bool checksumOk(const char* line)
{
    int sum = 0;
    for (int i = 0; i < 68; ++i) {
        if (line[i] >= '0' && line[i] <= '9') { sum += line[i] - '0'; }
        else if (line[i] == '-') { sum += 1; }
    }
    return line[68] >= '0' && line[68] <= '9' && (sum % 10) == line[68] - '0';
}

int lineLength(const char* s)
{
    int n = 0;
    while (n < 70 && s[n] != 0 && s[n] != '\r' && s[n] != '\n') { ++n; }
    return n;
}

} // namespace

Fault parseTle(const char* name, const char* line1, const char* line2, Elements& out)
{
    if (!line1 || !line2 || lineLength(line1) < 69 || lineLength(line2) < 69
        || line1[0] != '1' || line2[0] != '2' || line1[1] != ' ' || line2[1] != ' ') {
        return Fault::BadLine;
    }
    if (!checksumOk(line1) || !checksumOk(line2)) { return Fault::BadChecksum; }
    if (!digitsOnly(line1, 2, 7) || std::memcmp(line1 + 2, line2 + 2, 5) != 0) {
        return digitsOnly(line1, 2, 7) ? Fault::CatalogMismatch : Fault::BadLine;
    }
    double cat, year, day, bstar, incl, raan, ecc, argp, ma, n;
    if (!number(line1, 3, 7, cat) || !number(line1, 19, 20, year) || !number(line1, 21, 32, day)
        || !implied(line1, 54, 61, bstar) || !number(line2, 9, 16, incl)
        || !number(line2, 18, 25, raan) || !number(line2, 27, 33, ecc)
        || !number(line2, 35, 42, argp) || !number(line2, 44, 51, ma)
        || !number(line2, 53, 63, n)) {
        return Fault::BadLine;
    }
    std::memset(&out, 0, sizeof out);
    if (name) {
        int len = 0;
        while (len < 24 && name[len] != 0 && name[len] != '\r' && name[len] != '\n') { ++len; }
        while (len > 0 && name[len - 1] == ' ') { --len; }
        std::memcpy(out.name, name, len);
    }
    out.catalog = int(cat);
    // Two-digit years: 57-99 are 1957-1999, 00-56 are 2000-2056.
    const int fullYear = int(year) + (year < 57 ? 2000 : 1900);
    const int y = fullYear - 1;
    const double daysToJan1 = 365.0 * (fullYear - 1970) + (y / 4 - 1969 / 4)
                              - (y / 100 - 1969 / 100) + (y / 400 - 1969 / 400);
    out.epochUnix = (daysToJan1 + day - 1.0) * 86400.0;
    out.bstar = bstar;
    out.inclRad = incl * kDeg;
    out.raanRad = raan * kDeg;
    out.ecc = ecc * 1.0e-7;
    out.argpRad = argp * kDeg;
    out.meanAnomRad = ma * kDeg;
    out.meanMotionRadMin = n * kTwoPi / 1440.0;
    return Fault::None;
}

Fault fromFields(const char* name, int catalog, double epochUnix, double meanMotionRevDay,
                 double ecc, double inclDeg, double raanDeg, double argpDeg,
                 double meanAnomDeg, double bstar, Elements& out)
{
    // Every comparison with a NaN is false, so "not in range" alone lets one
    // through, and an infinite mean motion is "above zero".
    if (!(ecc >= 0.0 && ecc < 1.0) || !(meanMotionRevDay > 0.0) || catalog <= 0
        || !std::isfinite(epochUnix) || !std::isfinite(meanMotionRevDay) || !std::isfinite(inclDeg)
        || !std::isfinite(raanDeg) || !std::isfinite(argpDeg) || !std::isfinite(meanAnomDeg)
        || !std::isfinite(bstar)) {
        return Fault::BadElements;
    }
    std::memset(&out, 0, sizeof out);
    if (name) {
        int len = 0;
        while (len < 24 && name[len] != 0) { ++len; }
        std::memcpy(out.name, name, len);
    }
    out.catalog = catalog;
    out.epochUnix = epochUnix;
    out.bstar = bstar;
    out.inclRad = inclDeg * kDeg;
    out.raanRad = raanDeg * kDeg;
    out.ecc = ecc;
    out.argpRad = argpDeg * kDeg;
    out.meanAnomRad = meanAnomDeg * kDeg;
    out.meanMotionRadMin = meanMotionRevDay * kTwoPi / 1440.0;
    return Fault::None;
}

Fault initOrbit(const Elements& el, Orbit& o)
{
    if (!(el.ecc >= 0.0 && el.ecc < 1.0) || !(el.meanMotionRadMin > 0.0)) {
        return Fault::BadElements;
    }
    o.el = el;
    const double ecco = el.ecc;
    const double x2o3 = 2.0 / 3.0;

    const double eccsq = ecco * ecco;
    const double omeosq = 1.0 - eccsq;
    const double rteosq = std::sqrt(omeosq);
    const double cosio = std::cos(el.inclRad);
    const double sinio = std::sin(el.inclRad);
    const double cosio2 = cosio * cosio;

    // Take the published (Kozai) mean motion back to the model's own.
    const double ak = std::pow(kXke / el.meanMotionRadMin, x2o3);
    const double d1 = 0.75 * kJ2 * (3.0 * cosio2 - 1.0) / (rteosq * omeosq);
    double del = d1 / (ak * ak);
    const double adel = ak * (1.0 - del * del - del * (1.0 / 3.0 + 134.0 * del * del / 81.0));
    del = d1 / (adel * adel);
    o.no = el.meanMotionRadMin / (1.0 + del);
    // The 225-minute limit is on the model's own mean motion, as in the reference code.
    if (!(o.no > 0.0) || kTwoPi / o.no >= 225.0) { return Fault::DeepSpace; }
    o.ao = std::pow(kXke / o.no, x2o3);
    const double po = o.ao * omeosq;
    o.con42 = 1.0 - 5.0 * cosio2;
    o.con41 = -o.con42 - cosio2 - cosio2;
    const double posq = po * po;
    const double rp = o.ao * (1.0 - ecco);
    if (rp < 1.0) { return Fault::Decayed; }

    o.simple = rp < 220.0 / kRe + 1.0;
    double sfour = 78.0 / kRe + 1.0;
    double qzms24 = std::pow((120.0 - 78.0) / kRe, 4.0);
    const double perige = (rp - 1.0) * kRe;
    if (perige < 156.0) {
        sfour = perige - 78.0;
        if (perige < 98.0) { sfour = 20.0; }
        qzms24 = std::pow((120.0 - sfour) / kRe, 4.0);
        sfour = sfour / kRe + 1.0;
    }
    const double pinvsq = 1.0 / posq;
    const double tsi = 1.0 / (o.ao - sfour);
    o.eta = o.ao * ecco * tsi;
    const double etasq = o.eta * o.eta;
    const double eeta = ecco * o.eta;
    const double psisq = std::fabs(1.0 - etasq);
    const double coef = qzms24 * std::pow(tsi, 4.0);
    const double coef1 = coef / std::pow(psisq, 3.5);
    const double cc2 = coef1 * o.no
        * (o.ao * (1.0 + 1.5 * etasq + eeta * (4.0 + etasq))
           + 0.375 * kJ2 * tsi / psisq * o.con41 * (8.0 + 3.0 * etasq * (8.0 + etasq)));
    o.cc1 = el.bstar * cc2;
    double cc3 = 0.0;
    if (ecco > 1.0e-4) { cc3 = -2.0 * coef * tsi * kJ3oJ2 * o.no * sinio / ecco; }
    o.x1mth2 = 1.0 - cosio2;
    o.cc4 = 2.0 * o.no * coef1 * o.ao * omeosq
        * (o.eta * (2.0 + 0.5 * etasq) + ecco * (0.5 + 2.0 * etasq)
           - kJ2 * tsi / (o.ao * psisq)
                 * (-3.0 * o.con41 * (1.0 - 2.0 * eeta + etasq * (1.5 - 0.5 * eeta))
                    + 0.75 * o.x1mth2 * (2.0 * etasq - eeta * (1.0 + etasq))
                          * std::cos(2.0 * el.argpRad)));
    o.cc5 = 2.0 * coef1 * o.ao * omeosq * (1.0 + 2.75 * (etasq + eeta) + eeta * etasq);
    const double cosio4 = cosio2 * cosio2;
    const double temp1 = 1.5 * kJ2 * pinvsq * o.no;
    const double temp2 = 0.5 * temp1 * kJ2 * pinvsq;
    const double temp3 = -0.46875 * kJ4 * pinvsq * pinvsq * o.no;
    o.mdot = o.no + 0.5 * temp1 * rteosq * o.con41
             + 0.0625 * temp2 * rteosq * (13.0 - 78.0 * cosio2 + 137.0 * cosio4);
    o.argpdot = -0.5 * temp1 * o.con42
                + 0.0625 * temp2 * (7.0 - 114.0 * cosio2 + 395.0 * cosio4)
                + temp3 * (3.0 - 36.0 * cosio2 + 49.0 * cosio4);
    const double xhdot1 = -temp1 * cosio;
    o.nodedot = xhdot1 + (0.5 * temp2 * (4.0 - 19.0 * cosio2)
                          + 2.0 * temp3 * (3.0 - 7.0 * cosio2)) * cosio;
    o.omgcof = el.bstar * cc3 * std::cos(el.argpRad);
    o.xmcof = 0.0;
    if (ecco > 1.0e-4) { o.xmcof = -x2o3 * coef * el.bstar / eeta; }
    o.nodecf = 3.5 * omeosq * xhdot1 * o.cc1;
    o.t2cof = 1.5 * o.cc1;
    const double temp4 = 1.5e-12;
    if (std::fabs(cosio + 1.0) > temp4) {
        o.xlcof = -0.25 * kJ3oJ2 * sinio * (3.0 + 5.0 * cosio) / (1.0 + cosio);
    } else {
        o.xlcof = -0.25 * kJ3oJ2 * sinio * (3.0 + 5.0 * cosio) / temp4;
    }
    o.aycof = -0.5 * kJ3oJ2 * sinio;
    const double delmotemp = 1.0 + o.eta * std::cos(el.meanAnomRad);
    o.delmo = delmotemp * delmotemp * delmotemp;
    o.sinmao = std::sin(el.meanAnomRad);
    o.x7thm1 = 7.0 * cosio2 - 1.0;
    o.d2 = o.d3 = o.d4 = o.t3cof = o.t4cof = o.t5cof = 0.0;
    if (!o.simple) {
        const double cc1sq = o.cc1 * o.cc1;
        o.d2 = 4.0 * o.ao * tsi * cc1sq;
        const double temp = o.d2 * tsi * o.cc1 / 3.0;
        o.d3 = (17.0 * o.ao + sfour) * temp;
        o.d4 = 0.5 * temp * o.ao * tsi * (221.0 * o.ao + 31.0 * sfour) * o.cc1;
        o.t3cof = o.d2 + 2.0 * cc1sq;
        o.t4cof = 0.25 * (3.0 * o.d3 + o.cc1 * (12.0 * o.d2 + 10.0 * cc1sq));
        o.t5cof = 0.2 * (3.0 * o.d4 + 12.0 * o.cc1 * o.d3 + 6.0 * o.d2 * o.d2
                         + 15.0 * cc1sq * (2.0 * o.d2 + cc1sq));
    }
    return Fault::None;
}

Fault propagate(const Orbit& o, double unixTime, Vec3& r, Vec3& v)
{
    const Elements& el = o.el;
    const double t = (unixTime - el.epochUnix) / 60.0;
    const double x2o3 = 2.0 / 3.0;

    // Secular drag and gravity.
    const double xmdf = el.meanAnomRad + o.mdot * t;
    const double argpdf = el.argpRad + o.argpdot * t;
    const double nodedf = el.raanRad + o.nodedot * t;
    double argpm = argpdf;
    double mm = xmdf;
    const double t2 = t * t;
    double nodem = nodedf + o.nodecf * t2;
    double tempa = 1.0 - o.cc1 * t;
    double tempe = el.bstar * o.cc4 * t;
    double templ = o.t2cof * t2;
    if (!o.simple) {
        const double delomg = o.omgcof * t;
        const double delmtemp = 1.0 + o.eta * std::cos(xmdf);
        const double delm = o.xmcof * (delmtemp * delmtemp * delmtemp - o.delmo);
        const double temp = delomg + delm;
        mm = xmdf + temp;
        argpm = argpdf - temp;
        const double t3 = t2 * t;
        const double t4 = t3 * t;
        tempa = tempa - o.d2 * t2 - o.d3 * t3 - o.d4 * t4;
        tempe = tempe + el.bstar * o.cc5 * (std::sin(mm) - o.sinmao);
        templ = templ + o.t3cof * t3 + t4 * (o.t4cof + t * o.t5cof);
    }
    double nm = o.no;
    double em = el.ecc;
    const double inclm = el.inclRad;
    if (nm <= 0.0) { return Fault::BadElements; }
    const double am = std::pow(kXke / nm, x2o3) * tempa * tempa;
    nm = kXke / std::pow(am, 1.5);
    em = em - tempe;
    if (em >= 1.0 || em < -0.001) { return Fault::Decayed; }
    if (em < 1.0e-6) { em = 1.0e-6; }
    mm = mm + o.no * templ;
    double xlm = mm + argpm + nodem;
    nodem = std::fmod(nodem, kTwoPi);
    argpm = std::fmod(argpm, kTwoPi);
    xlm = std::fmod(xlm, kTwoPi);
    mm = std::fmod(xlm - argpm - nodem, kTwoPi);

    const double sinip = std::sin(inclm);
    const double cosip = std::cos(inclm);

    // Long-period terms.
    const double axnl = em * std::cos(argpm);
    double temp = 1.0 / (am * (1.0 - em * em));
    const double aynl = em * std::sin(argpm) + temp * o.aycof;
    const double xl = mm + argpm + nodem + temp * o.xlcof * axnl;

    // Kepler's equation.
    const double u = std::fmod(xl - nodem, kTwoPi);
    double eo1 = u;
    double tem5 = 9999.9;
    double sineo1 = 0.0, coseo1 = 0.0;
    for (int k = 0; k < 10 && std::fabs(tem5) >= 1.0e-12; ++k) {
        sineo1 = std::sin(eo1);
        coseo1 = std::cos(eo1);
        tem5 = 1.0 - coseo1 * axnl - sineo1 * aynl;
        tem5 = (u - aynl * coseo1 + axnl * sineo1 - eo1) / tem5;
        if (std::fabs(tem5) >= 0.95) { tem5 = tem5 > 0.0 ? 0.95 : -0.95; }
        eo1 += tem5;
    }

    // Short-period terms.
    const double ecose = axnl * coseo1 + aynl * sineo1;
    const double esine = axnl * sineo1 - aynl * coseo1;
    const double el2 = axnl * axnl + aynl * aynl;
    const double pl = am * (1.0 - el2);
    if (pl < 0.0) { return Fault::Decayed; }
    const double rl = am * (1.0 - ecose);
    const double rdotl = std::sqrt(am) * esine / rl;
    const double rvdotl = std::sqrt(pl) / rl;
    const double betal = std::sqrt(1.0 - el2);
    temp = esine / (1.0 + betal);
    const double sinu = am / rl * (sineo1 - aynl - axnl * temp);
    const double cosu = am / rl * (coseo1 - axnl + aynl * temp);
    double su = std::atan2(sinu, cosu);
    const double sin2u = (cosu + cosu) * sinu;
    const double cos2u = 1.0 - 2.0 * sinu * sinu;
    temp = 1.0 / pl;
    const double temp1 = 0.5 * kJ2 * temp;
    const double temp2 = temp1 * temp;
    const double mrt = rl * (1.0 - 1.5 * temp2 * betal * o.con41) + 0.5 * temp1 * o.x1mth2 * cos2u;
    su = su - 0.25 * temp2 * o.x7thm1 * sin2u;
    const double xnode = nodem + 1.5 * temp2 * cosip * sin2u;
    const double xinc = inclm + 1.5 * temp2 * cosip * sinip * cos2u;
    const double mvt = rdotl - nm * temp1 * o.x1mth2 * sin2u / kXke;
    const double rvdot = rvdotl + nm * temp1 * (o.x1mth2 * cos2u + 1.5 * o.con41) / kXke;

    const double sinsu = std::sin(su), cossu = std::cos(su);
    const double snod = std::sin(xnode), cnod = std::cos(xnode);
    const double sini = std::sin(xinc), cosi = std::cos(xinc);
    const double xmx = -snod * cosi;
    const double xmy = cnod * cosi;
    const double ux = xmx * sinsu + cnod * cossu;
    const double uy = xmy * sinsu + snod * cossu;
    const double uz = sini * sinsu;
    const double vx = xmx * cossu - cnod * sinsu;
    const double vy = xmy * cossu - snod * sinsu;
    const double vz = sini * cossu;

    r = {mrt * ux * kRe, mrt * uy * kRe, mrt * uz * kRe};
    v = {(mvt * ux + rvdot * vx) * kVkmPerSec, (mvt * uy + rvdot * vy) * kVkmPerSec,
         (mvt * uz + rvdot * vz) * kVkmPerSec};
    if (mrt < 1.0) { return Fault::Decayed; }
    return Fault::None;
}

Fault look(const Orbit& orbit, const Station& st, double unixTime, Look& out)
{
    Vec3 r, v;
    const Fault f = propagate(orbit, unixTime, r, v);
    if (f != Fault::None) { return f; }

    // Turn the satellite into the earth-fixed frame.
    const double g = gmst(unixTime);
    const double cg = std::cos(g), sg = std::sin(g);
    const Vec3 re = {cg * r.x + sg * r.y, -sg * r.x + cg * r.y, r.z};
    const Vec3 ve = {cg * v.x + sg * v.y + kEarthRotRadS * re.y,
                     -sg * v.x + cg * v.y - kEarthRotRadS * re.x, v.z};

    const double lat = st.latDeg * kDeg, lon = st.lonDeg * kDeg;
    const double sl = std::sin(lat), cl = std::cos(lat);
    const double so = std::sin(lon), co = std::cos(lon);
    const double e2 = kFlat * (2.0 - kFlat);
    const double nrad = kReWgs84 / std::sqrt(1.0 - e2 * sl * sl);
    const double h = st.altM / 1000.0;
    const Vec3 site = {(nrad + h) * cl * co, (nrad + h) * cl * so, (nrad * (1.0 - e2) + h) * sl};

    const Vec3 d = {re.x - site.x, re.y - site.y, re.z - site.z};
    const double range = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    const double south = sl * co * d.x + sl * so * d.y - cl * d.z;
    const double east = -so * d.x + co * d.y;
    const double up = cl * co * d.x + cl * so * d.y + sl * d.z;
    double az = std::atan2(east, -south) / kDeg;
    if (az < 0.0) { az += 360.0; }
    out.azDeg = az;
    out.elDeg = std::asin(up / range) / kDeg;
    out.rangeKm = range;
    out.rangeRateKmS = (d.x * ve.x + d.y * ve.y + d.z * ve.z) / range;
    return Fault::None;
}

double downlinkHz(double restHz, double rangeRateKmS)
{
    return restHz * (1.0 - rangeRateKmS / kLightKmS);
}

double uplinkHz(double restHz, double rangeRateKmS)
{
    return restHz / (1.0 - rangeRateKmS / kLightKmS);
}

namespace {

bool elevation(const Orbit& o, const Station& st, double t, double& el)
{
    Look l;
    if (look(o, st, t, l) != Fault::None) { return false; }
    el = l.elDeg;
    return true;
}

// The moment the elevation crosses the limit between a and b, to 0.05 s.
double crossing(const Orbit& o, const Station& st, double a, double b, double minEl, bool rising)
{
    for (int i = 0; i < 40 && b - a > 0.05; ++i) {
        const double mid = 0.5 * (a + b);
        double el = 0.0;
        if (!elevation(o, st, mid, el)) { break; }
        if ((el >= minEl) == rising) { b = mid; } else { a = mid; }
    }
    return 0.5 * (a + b);
}

} // namespace

bool nextPass(const Orbit& o, const Station& st, double fromUnix, double minElDeg,
              double searchHours, Pass& out)
{
    // 20 s steps: a pass that clears the limit for less than that is no use.
    const double step = 20.0;
    // With a NaN or infinite end the search below would never stop for a
    // satellite that does not rise.
    if (!std::isfinite(fromUnix) || !std::isfinite(minElDeg) || !std::isfinite(searchHours)
        || !(searchHours > 0.0)) {
        return false;
    }
    if (searchHours > kMaxSearchHours) { searchHours = kMaxSearchHours; }
    const double end = fromUnix + searchHours * 3600.0;
    double prevT = fromUnix, prevEl = 0.0;
    if (!elevation(o, st, prevT, prevEl)) { return false; }
    bool up = prevEl >= minElDeg;
    out = Pass{};
    out.inProgress = up;
    if (up) {
        // Already up: the pass began before fromUnix. Step back to where it
        // rose, so the rise, the highest point and the track are those of the
        // whole pass and not of what is left of it. A satellite that never
        // sets (none in a day back) keeps fromUnix.
        out.aosUnix = fromUnix;
        double laterT = fromUnix;
        for (double t = fromUnix - step; t >= fromUnix - 24.0 * 3600.0; t -= step) {
            double el = 0.0;
            if (!elevation(o, st, t, el)) { break; }
            if (el < minElDeg) {
                out.aosUnix = crossing(o, st, t, laterT, minElDeg, true);
                break;
            }
            laterT = t;
        }
    }
    for (double t = fromUnix + step; ; t += step) {
        if (!up && prevT > end) { return false; }
        if (up && t > end + 6.0 * 3600.0) { return false; }
        double el = 0.0;
        if (!elevation(o, st, t, el)) { return false; }
        if (!up && el >= minElDeg) {
            up = true;
            out.aosUnix = crossing(o, st, prevT, t, minElDeg, true);
            if (out.aosUnix > end) { return false; }
        } else if (up && el < minElDeg) {
            out.losUnix = crossing(o, st, prevT, t, minElDeg, false);
            break;
        }
        prevT = t;
        prevEl = el;
    }
    // Highest point: narrow in on it between rise and set.
    double a = out.aosUnix, b = out.losUnix;
    for (int i = 0; i < 60 && b - a > 0.1; ++i) {
        const double m1 = a + (b - a) / 3.0, m2 = b - (b - a) / 3.0;
        double e1 = 0.0, e2 = 0.0;
        if (!elevation(o, st, m1, e1) || !elevation(o, st, m2, e2)) { return false; }
        if (e1 < e2) { a = m1; } else { b = m2; }
    }
    out.tcaUnix = 0.5 * (a + b);
    Look l;
    if (look(o, st, out.tcaUnix, l) != Fault::None) { return false; }
    out.peakElDeg = l.elDeg;
    out.peakAzDeg = l.azDeg;
    if (look(o, st, out.aosUnix, l) != Fault::None) { return false; }
    out.aosAzDeg = l.azDeg;
    if (look(o, st, out.losUnix, l) != Fault::None) { return false; }
    out.losAzDeg = l.azDeg;
    return true;
}

} // namespace satcore
