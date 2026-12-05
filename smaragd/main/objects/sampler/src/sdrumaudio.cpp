#include "app/objects/sampler/sdrumaudio.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace sdrumkit {

namespace {

const double kPi = 3.14159265358979323846;

// An in-place radix-2 FFT; n is a power of two.
void fft( std::vector<std::complex<double>> &a )
{
    const size_t n = a.size();
    for( size_t i = 1, j = 0; i < n; ++i ) {
        size_t bit = n >> 1;
        for( ; j & bit; bit >>= 1 ) j ^= bit;
        j ^= bit;
        if( i < j ) std::swap( a[i], a[j] );
    }
    for( size_t len = 2; len <= n; len <<= 1 ) {
        const double ang = -2.0 * kPi / (double)len;
        const std::complex<double> wl( std::cos( ang ), std::sin( ang ) );
        for( size_t i = 0; i < n; i += len ) {
            std::complex<double> w( 1.0, 0.0 );
            for( size_t k = 0; k < len / 2; ++k ) {
                const std::complex<double> u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k]           = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

// The power spectrum (bins 0..n/2) of `win` samples from `at`, Hann-windowed
// and zero-padded to n. Samples past the end count as silence.
std::vector<double> power( const float *x, int frames, int at, int win, int n )
{
    std::vector<std::complex<double>> a( (size_t)n );
    for( int i = 0; i < win && i < n; ++i ) {
        const int    s = at + i;
        const double w = 0.5 - 0.5 * std::cos( 2.0 * kPi * ( i + 0.5 ) / win );
        a[(size_t)i] = s >= 0 && s < frames ? (double)x[s] * w : 0.0;
    }
    fft( a );
    std::vector<double> p( (size_t)n / 2 + 1 );
    for( size_t k = 0; k < p.size(); ++k ) p[k] = std::norm( a[k] );
    return p;
}

int pow2AtLeast( int v )
{
    int n = 1;
    while( n < v ) n <<= 1;
    return n;
}

}  // namespace

AudioFeatures analyseAudio( const float *x, int frames, int rate )
{
    AudioFeatures f;
    if( !x || rate <= 0 || frames < rate / 100 ) return f;

    // The envelope: RMS per 5 ms hop, in dB below the loudest hop.
    const int hop = std::max( 1, rate / 200 );
    std::vector<double> env;
    for( int at = 0; at < frames; at += hop ) {
        double s = 0.0;
        const int end = std::min( frames, at + hop );
        for( int i = at; i < end; ++i ) s += (double)x[i] * x[i];
        env.push_back( s / std::max( 1, end - at ) );
    }
    const auto   loudest = std::max_element( env.begin(), env.end() );
    const double top     = *loudest;
    if( top < 1e-10 ) return f;   // silence (-100 dB)
    const int peak = (int)( loudest - env.begin() );
    std::vector<double> db( env.size() );
    for( size_t i = 0; i < env.size(); ++i ) db[i] = 10.0 * std::log10( std::max( env[i], 1e-20 ) / top );
    int onsetHop = 0;
    while( onsetHop < peak && db[(size_t)onsetHop] < -20.0 ) ++onsetHop;
    const int onset = onsetHop * hop;

    // DECAY: to -30 dB; or the slope of the tail the file holds, down to
    // -45 dB, extrapolated to -30.
    const double hopSec = (double)hop / rate;
    int below = -1;
    for( size_t i = (size_t)peak; i < db.size(); ++i )
        if( db[i] <= -30.0 ) { below = (int)i; break; }
    if( below >= 0 ) {
        f.decay = ( below - peak ) * hopSec;
    } else {
        double n = 0, st = 0, sd = 0, stt = 0, std_ = 0;
        for( size_t i = (size_t)peak; i < db.size(); ++i ) {
            const double t = ( (double)i - peak ) * hopSec;
            n += 1; st += t; sd += db[i]; stt += t * t; std_ += t * db[i];
        }
        const double den   = n * stt - st * st;
        const double slope = n >= 3 && den > 0 ? ( n * std_ - st * sd ) / den : 0.0;   // dB/s
        const double held  = ( (double)db.size() - peak ) * hopSec;
        f.decay = slope < -1.0 ? std::max( held, -30.0 / slope ) : std::max( held, 30.0 );
    }

    // THE SPECTRUM of the first 150 ms: 2048-point frames, half overlapping.
    const int nfft = pow2AtLeast( std::max( 256, rate * 2048 / 48000 ) );
    const int span = std::max( nfft, rate * 150 / 1000 );
    std::vector<double> acc( (size_t)nfft / 2 + 1, 0.0 );
    for( int at = onset; at < onset + span && at < frames; at += nfft / 2 ) {
        const std::vector<double> p = power( x, frames, at, nfft, nfft );
        for( size_t k = 0; k < acc.size(); ++k ) acc[k] += p[k];
    }
    const double binHz = (double)rate / nfft;
    double total = 0, low = 0, body = 0, high = 0, moment = 0;
    double logSum = 0, linSum = 0;
    int    flatBins = 0;
    const double nyq = rate / 2.0;
    for( size_t k = 1; k < acc.size(); ++k ) {
        const double hz = k * binHz, p = acc[k];
        if( hz < 20.0 ) continue;
        total += p;
        moment += hz * p;
        if( hz < 150.0 ) low += p;
        if( hz < 400.0 ) body += p;
        if( hz > 5000.0 ) high += p;
        if( hz >= 200.0 && hz <= std::min( 16000.0, nyq ) ) {
            logSum += std::log( p + 1e-30 );
            linSum += p;
            ++flatBins;
        }
    }
    if( total <= 0.0 ) return f;
    f.centroid = moment / total;
    f.low      = low / total;
    f.body     = body / total;
    f.high     = high / total;
    f.flatness = flatBins > 0 && linSum > 0.0
                     ? std::exp( logSum / flatBins ) / ( linSum / flatBins )
                     : 0.0;

    // PITCH: the body, 40 ms after the onset, ~85 ms long, finely padded.
    {
        const int win = std::max( 64, rate * 85 / 1000 );
        const int n   = pow2AtLeast( win * 4 );
        const std::vector<double> p = power( x, frames, onset + rate * 80 / 1000, win, n );
        const double hz = (double)rate / n;
        size_t best = 0;
        for( size_t k = (size_t)std::ceil( 30.0 / hz ); k + 1 < p.size() && k * hz <= 400.0; ++k )
            if( best == 0 || p[k] > p[best] ) best = k;
        if( best > 0 && p[best] > 0.0 ) {
            double shift = 0.0;
            const double a = p[best - 1], b = p[best], c = p[best + 1];
            const double d = a - 2.0 * b + c;
            if( d < 0.0 ) shift = 0.5 * ( a - c ) / d;
            f.pitch = ( best + shift ) * hz;
        }
    }
    f.valid = true;
    return f;
}

Role classifyAudio( const AudioFeatures &f )
{
    if( !f.valid ) return Role::None;
    // A HIT DECAYS: a sound that holds its level (a drone, a texture, a pad)
    // is no drum, whatever its spectrum.
    if( f.decay >= 8.0 ) return Role::None;
    // METAL: sizzle and no body.
    if( f.high >= 0.50 && f.body <= 0.02 ) {
        if( f.decay < kClosedHatMaxDecay ) return Role::ClosedHat;
        if( f.decay < 1.2 ) return Role::OpenHat;
        return Role::Crash;
    }
    // DRUM: a pitched body, little noise; kick below 80 Hz, tom above.
    if( f.body >= 0.80 && f.flatness <= 0.10 ) {
        if( f.pitch > 0.0 && f.pitch < 76.0 ) return Role::Kick;
        if( f.pitch >= 76.0 ) return Role::Tom;
        return Role::None;
    }
    // SNARE: a body under noise.
    if( f.body >= 0.02 && f.flatness >= 0.15 )
        return Role::Snare;
    return Role::None;
}

Role hatByDecay( const AudioFeatures &f )
{
    if( !f.valid ) return Role::None;
    return f.decay < kClosedHatMaxDecay ? Role::ClosedHat : Role::OpenHat;
}

QString featuresText( const AudioFeatures &f )
{
    if( !f.valid ) return QStringLiteral( "none" );
    return QStringLiteral( "centroid=%1Hz;low=%2;body=%3;high=%4;flat=%5;decay=%6s;pitch=%7Hz" )
        .arg( std::lround( f.centroid ) )
        .arg( f.low, 0, 'f', 2 )
        .arg( f.body, 0, 'f', 2 )
        .arg( f.high, 0, 'f', 2 )
        .arg( f.flatness, 0, 'f', 2 )
        .arg( f.decay, 0, 'f', 2 )
        .arg( std::lround( f.pitch ) );
}

}  // namespace sdrumkit
