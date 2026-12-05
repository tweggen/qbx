#ifndef _DRUMSYNTH_H_
#define _DRUMSYNTH_H_

// drumsynth.h — SYNTHESISED drum hits with parameter variation, the test set
// of QBX-351 stage 2 (the audio fallback). TEST-ONLY.
//
// Every sound here is generated: no recording, no third-party sample, no name
// of a pack, vendor or machine (the author's legal rule of 2026-12-03). The
// models are textbook analogue-style recipes (a swept sine for a kick, a sine
// body under noise for a snare, six detuned square waves through a high-pass
// for metal), and every parameter is drawn from a range per family, so one
// seed is one test set. The RANGES were fixed before the classifier was
// measured on them, and are not to be narrowed to flatter it: a hit the
// classifier misses is a number for the PR, not a range to edit.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace drumsynth {

enum class Family { Kick, Snare, ClosedHat, OpenHat, Cymbal, Tom };
inline const char *familyName( Family f )
{
    switch( f ) {
    case Family::Kick:      return "kick";
    case Family::Snare:     return "snare";
    case Family::ClosedHat: return "closed-hat";
    case Family::OpenHat:   return "open-hat";
    case Family::Cymbal:    return "cymbal";
    case Family::Tom:       return "tom";
    }
    return "?";
}
const Family kFamilies[] = { Family::Kick, Family::Snare, Family::ClosedHat,
                             Family::OpenHat, Family::Cymbal, Family::Tom };

// A 32-bit LCG: the same seed, the same set, on every platform.
struct Rng {
    uint32_t s;
    double unit()   // [0, 1)
    {
        s = s * 1664525u + 1013904223u;
        return (double)( s >> 8 ) / (double)( 1u << 24 );
    }
    double in( double lo, double hi ) { return lo + ( hi - lo ) * unit(); }
    double noise() { return unit() * 2.0 - 1.0; }
};

// An RBJ biquad.
struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    static Biquad make( bool highpass, double hz, double q, int rate )
    {
        const double w = 2.0 * 3.14159265358979323846 * hz / rate, c = std::cos( w );
        const double al = std::sin( w ) / ( 2.0 * q ), a0 = 1.0 + al;
        Biquad f;
        if( highpass ) {
            f.b0 = ( 1.0 + c ) / 2.0 / a0; f.b1 = -( 1.0 + c ) / a0; f.b2 = f.b0;
        } else {
            f.b0 = ( 1.0 - c ) / 2.0 / a0; f.b1 = ( 1.0 - c ) / a0; f.b2 = f.b0;
        }
        f.a1 = -2.0 * c / a0;
        f.a2 = ( 1.0 - al ) / a0;
        return f;
    }
    double run( double x )
    {
        const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1; x1 = x; y2 = y1; y1 = y;
        return y;
    }
};

struct Hit {
    Family             family;
    int                rate;
    std::vector<float> x;
    std::string        params;   // what was drawn, for a miss's log line
};

inline Hit make( Family fam, Rng &r )
{
    Hit h;
    h.family = fam;
    h.rate   = r.unit() < 0.5 ? 44100 : 48000;
    const int    rate  = h.rate;
    const double twoPi = 6.283185307179586;
    const double gain  = r.in( 0.3, 1.0 );
    const double pre   = r.in( 0.0, 0.02 );   // silence before the hit
    double       len   = 0.5;
    char         buf[256];

    // The parameters, per family.
    double f0 = 0, f1 = 0, sweep = 0, kAmp = 0, kNoise = 0, noiseAmt = 0, cut = 0, base = 0,
           part2 = 0;
    switch( fam ) {
    case Family::Kick:
        f1 = r.in( 42.0, 68.0 ); f0 = f1 * r.in( 2.0, 5.0 ); sweep = r.in( 25.0, 60.0 );
        kAmp = r.in( 5.0, 14.0 ); noiseAmt = r.in( 0.0, 0.3 ); len = r.in( 0.3, 1.0 );
        std::snprintf( buf, sizeof buf, "f %.0f->%.0f Hz sweep %.0f/s decay %.1f/s click %.2f",
                       f0, f1, sweep, kAmp, noiseAmt );
        break;
    case Family::Tom:
        f1 = r.in( 75.0, 260.0 ); f0 = f1 * r.in( 1.1, 1.5 ); sweep = r.in( 10.0, 30.0 );
        kAmp = r.in( 4.0, 10.0 ); noiseAmt = r.in( 0.0, 0.15 ); part2 = r.in( 0.0, 0.4 );
        len = r.in( 0.4, 1.2 );
        std::snprintf( buf, sizeof buf, "f %.0f->%.0f Hz sweep %.0f/s decay %.1f/s stick %.2f p2 %.2f",
                       f0, f1, sweep, kAmp, noiseAmt, part2 );
        break;
    case Family::Snare:
        f1 = r.in( 150.0, 260.0 ); f0 = f1 * r.in( 1.0, 1.3 ); sweep = 40.0;
        part2 = r.in( 0.2, 0.6 );                 // the body's level
        noiseAmt = r.in( 0.4, 0.9 ); kNoise = r.in( 10.0, 25.0 ); kAmp = r.in( 15.0, 30.0 );
        cut = r.in( 500.0, 3000.0 );              // the noise's high-pass
        len = r.in( 0.2, 0.5 );
        std::snprintf( buf, sizeof buf, "body %.0f Hz x%.2f decay %.1f/s, noise x%.2f hp %.0f Hz decay %.1f/s",
                       f1, part2, kAmp, noiseAmt, cut, kNoise );
        break;
    case Family::ClosedHat:
    case Family::OpenHat:
    case Family::Cymbal:
        base     = r.in( 300.0, 550.0 );
        noiseAmt = r.in( 0.3, 1.0 );
        cut      = fam == Family::Cymbal ? r.in( 3000.0, 6000.0 ) : r.in( 6000.0, 9000.0 );
        kAmp     = fam == Family::ClosedHat ? r.in( 25.0, 70.0 )
                 : fam == Family::OpenHat   ? r.in( 4.0, 9.0 )
                                            : r.in( 1.0, 2.5 );
        len      = fam == Family::ClosedHat ? r.in( 0.08, 0.3 )
                 : fam == Family::OpenHat   ? r.in( 0.4, 1.2 )
                                            : r.in( 1.0, 3.0 );
        std::snprintf( buf, sizeof buf, "metal base %.0f Hz noise x%.2f hp %.0f Hz decay %.1f/s len %.2fs",
                       base, noiseAmt, cut, kAmp, len );
        break;
    }
    h.params = buf;

    const int frames = (int)( ( pre + len ) * rate );
    h.x.assign( (size_t)frames, 0.0f );
    Biquad hp  = Biquad::make( true, cut > 0 ? cut : 1000.0, 0.707, rate );
    Biquad hp2 = Biquad::make( true, cut > 0 ? cut : 1000.0, 0.707, rate );
    Biquad lp  = Biquad::make( false, 3000.0, 0.707, rate );
    static const double ratios[6] = { 1.0, 1.4471, 1.6170, 1.9265, 2.5028, 2.6637 };
    double ph = 0.0, ph2 = 0.0, sq[6] = { 0, 0, 0, 0, 0, 0 };
    for( int i = 0; i < frames; ++i ) {
        const double t = (double)i / rate - pre;
        if( t < 0.0 ) {
            h.x[(size_t)i] = (float)( 1e-4 * r.noise() );   // a noise floor, -80 dB
            continue;
        }
        double v = 0.0;
        switch( fam ) {
        case Family::Kick: {
            const double f = f1 + ( f0 - f1 ) * std::exp( -t * sweep );
            ph += twoPi * f / rate;
            v = std::sin( ph ) * std::exp( -t * kAmp );
            v += noiseAmt * lp.run( r.noise() ) * std::exp( -t * 300.0 );   // the beater's click
            v = std::tanh( 1.5 * v ) / std::tanh( 1.5 );
            break;
        }
        case Family::Tom: {
            const double f = f1 + ( f0 - f1 ) * std::exp( -t * sweep );
            ph += twoPi * f / rate;
            ph2 += twoPi * 1.5 * f / rate;
            v = ( std::sin( ph ) + part2 * std::sin( ph2 ) ) * std::exp( -t * kAmp ) / ( 1.0 + part2 );
            v += noiseAmt * lp.run( r.noise() ) * std::exp( -t * 120.0 );
            break;
        }
        case Family::Snare: {
            const double f = f1 + ( f0 - f1 ) * std::exp( -t * sweep );
            ph += twoPi * f / rate;
            v = part2 * std::sin( ph ) * std::exp( -t * kAmp ) +
                noiseAmt * hp.run( r.noise() ) * std::exp( -t * kNoise );
            break;
        }
        default: {
            double m = 0.0;
            for( int k = 0; k < 6; ++k ) {
                sq[k] += base * ratios[k] / rate;
                sq[k] -= std::floor( sq[k] );
                m += sq[k] < 0.5 ? 1.0 : -1.0;
            }
            const double s = ( 1.0 - noiseAmt ) * m / 6.0 + noiseAmt * r.noise();
            v = 2.0 * hp2.run( hp.run( s ) ) * std::exp( -t * kAmp );
            break;
        }
        }
        h.x[(size_t)i] = (float)std::max( -1.0, std::min( 1.0, gain * v ) );
    }
    return h;
}

// `perFamily` hits of each family from one seed.
inline std::vector<Hit> set( uint32_t seed, int perFamily )
{
    Rng r{ seed };
    std::vector<Hit> out;
    for( int i = 0; i < perFamily; ++i )
        for( Family f : kFamilies ) out.push_back( make( f, r ) );
    return out;
}

}  // namespace drumsynth

#endif
