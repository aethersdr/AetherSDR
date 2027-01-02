#include "pd_align.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// Per-block loop gains of the phase tracker. With ~1024-sample blocks at
// 24 kHz this is a loop of about 1 Hz bandwidth: fast enough to follow the
// millihertz-to-hertz offsets two NCOs can have, slow enough that the
// amplifier's AM/PM (which moves at the envelope rate, hundreds of hertz and
// up) averages out inside each block instead of being tracked away.
#define PD_ALIGN_KP 0.3
#define PD_ALIGN_KI 0.05
// A delay estimate is trusted only above this normalized correlation.
#define PD_ALIGN_MIN_CORR 0.6
// Fractional-delay interpolator: windowed sinc, PD_ALIGN_TAPS taps centred
// on the wanted instant. 16 taps keep the error well below the feedback's
// noise for signals inside +-0.4 of the sample rate.
#define PD_ALIGN_TAPS 16
// Envelope averaging for the coarse delay search, in samples.
#define PD_ALIGN_COARSE 8
// The delay search needs at least this many samples past the longest lag.
#define PD_ALIGN_MIN_SPAN 4096
// How far the carrier-phase refinement searches either side of the envelope
// estimate, in samples. The FLEX-8600's transmit filter put the two apart by
// 3.3 samples at 24 kHz.
#define PD_ALIGN_PHASE_SPAN 8.0
// Another separate correlation peak this close to the best makes the delay
// ambiguous.
#define PD_ALIGN_REPEAT 0.98
// Fine delay search step, in samples.
#define PD_ALIGN_FINE_STEP 0.01

struct pd_align {
    int max_delay;
    int history;      // ring length, in complex samples
    double* ring;     // reference history, interleaved I/Q
    long long count;  // reference samples written since the last reset
    int delay;        // whole samples
    double frac;      // 0 <= frac < 1, extra fractional samples
    double taps[PD_ALIGN_TAPS];
    double phase;     // feedback de-rotation, radians
    double step;      // de-rotation per sample, radians
    double est_corr;  // correlation behind the last delay estimate
    double phase_corr;  // complex correlation at the refined delay
    double coherence; // match of the last pushed block
    double reference_floor, reference_power;
    int signal_present;
};

// Taps that read x(t0 - frac) from x[t0 - 7 .. t0 + 8] (tap k reads t0 - 7 + k).
static void frac_taps(double frac, double* h)
{
    double sum = 0;
    for (int k = 0; k < PD_ALIGN_TAPS; k++) {
        double m = (k - (PD_ALIGN_TAPS / 2 - 1)) + frac;   // offset from the wanted instant
        double s = fabs(m) < 1e-12 ? 1.0 : sin(M_PI * m) / (M_PI * m);
        double w = 0.5 + 0.5 * cos(M_PI * m / (PD_ALIGN_TAPS / 2 + 1));
        h[k] = s * w;
        sum += h[k];
    }
    for (int k = 0; k < PD_ALIGN_TAPS; k++)
        h[k] /= sum;
}

pd_align* pd_align_create(int max_delay, int history)
{
    if (max_delay < 0 || history <= max_delay)
        return NULL;
    pd_align* a = calloc(1, sizeof *a);
    if (!a)
        return NULL;
    a->ring = calloc((size_t)history * 2, sizeof(double));
    if (!a->ring) {
        free(a);
        return NULL;
    }
    a->max_delay = max_delay;
    a->history = history;
    return a;
}

void pd_align_destroy(pd_align* a)
{
    if (!a)
        return;
    free(a->ring);
    free(a);
}

static double env_corr(const double* etx, const double* erx, int span, double lag, int n,
                       const double* txiq, double mtx)
{
    // Correlation of the feedback envelope with the reference envelope
    // delayed by a fractional lag: rx[i + lag] against tx[i].
    int whole = (int)floor(lag);
    double frac = lag - whole, h[PD_ALIGN_TAPS];
    frac_taps(frac, h);
    double s = 0, ptx = 0, prx = 0;
    for (int i = PD_ALIGN_TAPS; i < span - PD_ALIGN_TAPS; i++) {
        // reference delayed by frac at instant i: taps around i
        double ri = 0, rq = 0;
        for (int k = 0; k < PD_ALIGN_TAPS; k++) {
            int j = i - (PD_ALIGN_TAPS / 2 - 1) + k;
            ri += h[k] * txiq[2 * j];
            rq += h[k] * txiq[2 * j + 1];
        }
        double e = hypot(ri, rq) - mtx;
        int r = i + whole;
        if (r >= n)
            break;
        s += e * erx[r];
        ptx += e * e;
        prx += erx[r] * erx[r];
    }
    (void)etx;
    return (ptx > 0 && prx > 0) ? s / sqrt(ptx * prx) : 0;
}

// Magnitude of the normalized complex correlation of the feedback against the
// reference delayed by a fractional lag. Unlike the envelope correlation it
// sees carrier phase, so it finds the *phase* delay, which is what the
// calibration needs; the two differ when a filter in the radio's transmit
// path has frequency-dependent group delay.
static double cplx_corr(int span, double lag, int n, const double* txiq, const double* rxiq)
{
    int whole = (int)floor(lag);
    double frac = lag - whole, h[PD_ALIGN_TAPS];
    frac_taps(frac, h);
    double zr = 0, zi = 0, ptx = 0, prx = 0;
    for (int i = PD_ALIGN_TAPS; i < span - PD_ALIGN_TAPS; i++) {
        int r = i + whole;
        if (r >= n)
            break;
        double ti = 0, tq = 0;
        for (int k = 0; k < PD_ALIGN_TAPS; k++) {
            int j = i - (PD_ALIGN_TAPS / 2 - 1) + k;
            ti += h[k] * txiq[2 * j];
            tq += h[k] * txiq[2 * j + 1];
        }
        double ri = rxiq[2 * r], rq = rxiq[2 * r + 1];
        zr += ri * ti + rq * tq;
        zi += rq * ti - ri * tq;
        ptx += ti * ti + tq * tq;
        prx += ri * ri + rq * rq;
    }
    return (ptx > 0 && prx > 0) ? hypot(zr, zi) / sqrt(ptx * prx) : 0;
}

double pd_align_estimate_delay(pd_align* a, const double* tx, const double* rx, int n)
{
    a->est_corr = 0;
    if (n - a->max_delay < PD_ALIGN_MIN_SPAN)
        return -1;
    double* etx = malloc(sizeof(double) * (size_t)n);
    double* erx = malloc(sizeof(double) * (size_t)n);
    if (!etx || !erx) {
        free(etx);
        free(erx);
        return -1;
    }
    double mtx = 0, mrx = 0;
    for (int i = 0; i < n; i++) {
        etx[i] = hypot(tx[2 * i], tx[2 * i + 1]);
        erx[i] = hypot(rx[2 * i], rx[2 * i + 1]);
        mtx += etx[i];
        mrx += erx[i];
    }
    mtx /= n;
    mrx /= n;
    for (int i = 0; i < n; i++) {
        etx[i] -= mtx;
        erx[i] -= mrx;
    }
    // Envelopes are immune to the NCO offset, so the search can't be fooled
    // by the feedback rotating against the reference.
    //
    // A loop delay of up to half a second is 12,000 lags: searched sample by
    // sample that is ~10^8 multiply-adds, seconds on a Cortex-A8. So search
    // envelopes averaged over PD_ALIGN_COARSE samples first, then only the
    // neighbourhood of the coarse peak at full rate.
    const int span = n - a->max_delay;
    int lo = 0, hi = a->max_delay;
    if (a->max_delay > 4 * PD_ALIGN_COARSE) {
        const int cn = n / PD_ALIGN_COARSE, cspan = span / PD_ALIGN_COARSE;
        const int cmax = a->max_delay / PD_ALIGN_COARSE;
        double* ctx = calloc((size_t)cn, sizeof(double));
        double* crx = calloc((size_t)cn, sizeof(double));
        double* curve = calloc((size_t)cmax + 1, sizeof(double));
        if (!ctx || !crx || !curve) {
            free(ctx);
            free(crx);
            free(curve);
            free(etx);
            free(erx);
            return -1;
        }
        for (int i = 0; i < cn * PD_ALIGN_COARSE; i++) {
            ctx[i / PD_ALIGN_COARSE] += etx[i];
            crx[i / PD_ALIGN_COARSE] += erx[i];
        }
        int cbest = 0;
        double cr = -2;
        for (int lag = 0; lag <= cmax; lag++) {
            double s = 0, ptx = 0, prx = 0;
            for (int i = 0; i < cspan; i++) {
                s += ctx[i] * crx[i + lag];
                ptx += ctx[i] * ctx[i];
                prx += crx[i + lag] * crx[i + lag];
            }
            double r = (ptx > 0 && prx > 0) ? s / sqrt(ptx * prx) : 0;
            curve[lag] = r;
            if (r > cr) {
                cr = r;
                cbest = lag;
            }
        }
        // A signal that repeats itself, such as a steady two-tone, matches just
        // as well a period later. Any of those lags would be a guess.
        int repeats = 0;
        for (int lag = 1; lag < cmax; lag++) {
            repeats |= lag != cbest && curve[lag] >= PD_ALIGN_REPEAT * cr
                && curve[lag] > curve[lag - 1] && curve[lag] >= curve[lag + 1];
        }
        free(ctx);
        free(crx);
        free(curve);
        if (repeats) {
            a->est_corr = cr;
            free(etx);
            free(erx);
            return -1;
        }
        lo = cbest * PD_ALIGN_COARSE - 2 * PD_ALIGN_COARSE;
        hi = cbest * PD_ALIGN_COARSE + 2 * PD_ALIGN_COARSE;
        if (lo < 0)
            lo = 0;
        if (hi > a->max_delay)
            hi = a->max_delay;
    }
    int best = -1;
    double bestr = 0;
    for (int lag = lo; lag <= hi; lag++) {
        double s = 0, ptx = 0, prx = 0;
        for (int i = 0; i < span; i++) {
            s += etx[i] * erx[i + lag];
            ptx += etx[i] * etx[i];
            prx += erx[i + lag] * erx[i + lag];
        }
        double r = (ptx > 0 && prx > 0) ? s / sqrt(ptx * prx) : 0;
        if (r > bestr) {
            bestr = r;
            best = lag;
        }
    }
    double result = -1;
    a->est_corr = bestr;
    if (bestr >= PD_ALIGN_MIN_CORR) {
        result = best;
        double fbest = bestr;
        for (double lag = best - 1.0; lag <= best + 1.0 + 1e-9; lag += PD_ALIGN_FINE_STEP) {
            if (lag < 0)
                continue;
            double r = env_corr(etx, erx, span, lag, n, tx, mtx);
            if (r > fbest) {
                fbest = r;
                result = lag;
            }
        }
        // Refine on carrier phase. Remove the NCO offset first: even 2 Hz
        // turns the phase by more than half a turn across the window. Its
        // estimate is the phase drift between blocks at the envelope delay.
        int whole = (int)floor(result);
        const int blk = 512;
        double prev = 0, drift = 0;
        int have = 0, used = 0;
        for (int b0 = 0; b0 + blk + whole < n && b0 + blk <= span; b0 += blk) {
            double zr = 0, zi = 0;
            for (int i = b0; i < b0 + blk; i++) {
                double ti = tx[2 * i], tq = tx[2 * i + 1];
                double ri = rx[2 * (i + whole)], rq = rx[2 * (i + whole) + 1];
                zr += ri * ti + rq * tq;
                zi += rq * ti - ri * tq;
            }
            double ph = atan2(zi, zr);
            if (have) {
                double d = ph - prev;
                while (d > M_PI) d -= 2 * M_PI;
                while (d < -M_PI) d += 2 * M_PI;
                drift += d;
                used++;
            }
            prev = ph;
            have = 1;
        }
        double w = used ? drift / used / blk : 0;   // radians per sample
        double* rx2 = malloc(sizeof(double) * 2 * (size_t)n);
        if (!rx2) {
            free(etx);
            free(erx);
            return result;
        }
        for (int i = 0; i < n; i++) {
            double c = cos(w * i), sn = sin(w * i);
            rx2[2 * i] = rx[2 * i] * c + rx[2 * i + 1] * sn;
            rx2[2 * i + 1] = rx[2 * i + 1] * c - rx[2 * i] * sn;
        }
        a->step = w;   // a head start for the tracker
        // A coarse pass over +-PD_ALIGN_PHASE_SPAN samples, then a fine pass
        // around its peak.
        double cbest = -1, clag = result;
        for (double lag = result - PD_ALIGN_PHASE_SPAN; lag <= result + PD_ALIGN_PHASE_SPAN + 1e-9; lag += 0.25) {
            if (lag < 0)
                continue;
            double r = cplx_corr(span, lag, n, tx, rx2);
            if (r > cbest) {
                cbest = r;
                clag = lag;
            }
        }
        for (double lag = clag - 0.25; lag <= clag + 0.25 + 1e-9; lag += PD_ALIGN_FINE_STEP) {
            if (lag < 0)
                continue;
            double r = cplx_corr(span, lag, n, tx, rx2);
            if (r > cbest) {
                cbest = r;
                clag = lag;
            }
        }
        free(rx2);
        result = clag;
        a->phase_corr = cbest;
    }
    free(etx);
    free(erx);
    return result;
}

void pd_align_set_delay(pd_align* a, double delay)
{
    if (!(delay >= 0))
        delay = 0;
    if (delay > a->max_delay)
        delay = a->max_delay;
    if (delay < PD_ALIGN_MIN_DELAY)
        delay = floor(delay + 0.5);
    a->delay = (int)floor(delay);
    a->frac = delay - a->delay;
    frac_taps(a->frac, a->taps);
}

double pd_align_delay(const pd_align* a) { return a->delay + a->frac; }

double pd_align_estimate_corr(const pd_align* a) { return a->est_corr; }
double pd_align_phase_corr(const pd_align* a) { return a->phase_corr; }
double pd_align_coherence(const pd_align* a) { return a->coherence; }

int pd_align_set_reference_floor(pd_align* a, double power)
{
    if (!a || !isfinite(power) || power < 0) return 0;
    a->reference_floor = power;
    return 1;
}
int pd_align_signal_present(const pd_align* a) { return a->signal_present; }
double pd_align_reference_power(const pd_align* a) { return a->reference_power; }

void pd_align_restart(pd_align* a)
{
    a->count = 0;
    a->signal_present = 0;
    a->reference_power = 0;
    memset(a->ring, 0, sizeof(double) * 2 * (size_t)a->history);
}

double pd_align_offset_hz(const pd_align* a, double rate)
{
    return a->step * rate / (2.0 * M_PI);
}

int pd_align_push(pd_align* a, const double* tx, const double* rx, int n,
                  double* tx_out, double* rx_out)
{
    if (n <= 0 || n + a->delay >= a->history)
        return 0;
    int valid = 0;
    double zr = 0, zi = 0, ptx = 0, prx = 0;
    for (int i = 0; i < n; i++) {
        // Store the new reference sample first: with zero delay the pair is
        // the sample that just arrived.
        long long t = a->count + i;
        int w = (int)(t % a->history);
        a->ring[2 * w] = tx[2 * i];
        a->ring[2 * w + 1] = tx[2 * i + 1];

        long long src = t - a->delay;
        if (src < 0)
            continue;
        double ti, tq;
        if (a->frac == 0) {
            int r = (int)(src % a->history);
            ti = a->ring[2 * r];
            tq = a->ring[2 * r + 1];
        } else {
            // reference at src - frac, from ring[src - 7 .. src + 8]
            long long first = src - (PD_ALIGN_TAPS / 2 - 1);
            if (first < 0 || src + PD_ALIGN_TAPS / 2 > t)
                continue;
            ti = tq = 0;
            for (int k = 0; k < PD_ALIGN_TAPS; k++) {
                int r = (int)((first + k) % a->history);
                ti += a->taps[k] * a->ring[2 * r];
                tq += a->taps[k] * a->ring[2 * r + 1];
            }
        }
        double c = cos(a->phase), s = sin(a->phase);
        double ri = rx[2 * i] * c + rx[2 * i + 1] * s;
        double rq = rx[2 * i + 1] * c - rx[2 * i] * s;
        a->phase += a->step;
        tx_out[2 * valid] = ti;
        tx_out[2 * valid + 1] = tq;
        rx_out[2 * valid] = ri;
        rx_out[2 * valid + 1] = rq;
        valid++;
        // z = sum(rx * conj(tx)): its angle is the residual phase of the
        // de-rotated feedback against the reference.
        zr += ri * ti + rq * tq;
        zi += rq * ti - ri * tq;
        ptx += ti * ti + tq * tq;
        prx += ri * ri + rq * rq;
    }
    a->count += n;
    a->coherence = (ptx > 0 && prx > 0) ? hypot(zr, zi) / sqrt(ptx * prx) : 0;
    a->reference_power = valid > 0 ? ptx / valid : 0;
    a->signal_present = valid > 0 && ptx > 0 && a->reference_power >= a->reference_floor;
    // Keep the clock/history advancing through pauses, without steering the
    // phase loop with receiver noise when the transmitter reference is quiet.
    if (a->signal_present && (zr != 0 || zi != 0)) {
        double err = atan2(zi, zr);
        a->phase += PD_ALIGN_KP * err;
        a->step += PD_ALIGN_KI * err / valid;
    }
    a->phase = fmod(a->phase, 2.0 * M_PI);
    return valid;
}

void pd_align_apply_estimate(pd_align* a, double delay, double correlation,
                             double phase_correlation, double offset_hz, double rate)
{
    pd_align_set_delay(a, delay);
    a->est_corr = correlation;
    a->phase_corr = phase_correlation;
    a->step = offset_hz * 2.0 * M_PI / rate;
    pd_align_restart(a);
}
