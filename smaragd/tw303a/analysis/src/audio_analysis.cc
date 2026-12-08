#include "tw/analysis/audio_analysis.h"
#include "tw/core/position_code.h"
#include "tw/core/twutf8path.h"   // before <sndfile.h>: the paths here are UTF-8
                                  // (QBX-151), and on Windows it brings what
                                  // sf_wchar_open's prototype needs
#include <sndfile.h>
#include <cmath>
#include <algorithm>
#include <cstring>

namespace audio {

bool readAudioFileInfo(const std::string &filename, AudioFileInfo &info,
                       std::string &error)
{
    info = AudioFileInfo{0, 0, 0};

    SF_INFO sfInfo;
    std::memset(&sfInfo, 0, sizeof(sfInfo));

    SNDFILE *infile = twSfOpenUtf8(filename, SFM_READ, &sfInfo);
    if (!infile) {
        error = std::string("Failed to open audio file: ") + sf_strerror(nullptr);
        return false;
    }

    info.frameCount   = (int64_t) sfInfo.frames;
    info.channelCount = sfInfo.channels;
    info.sampleRate   = sfInfo.samplerate;
    sf_close(infile);
    return true;
}

AcousticMetrics analyzeWavFile(const std::string &filename, std::string &error,
                               int channelIndex)
{
    // The whole file IS a region: frameCount < 0 means "to the end". This used
    // to open the file itself only to pass sfInfo.frames back down, and passed
    // a hard-coded -1 for the channel — so `channel=` was silently dropped on
    // every whole-file assertion.
    return analyzeWavFileRegion(filename, 0, -1, channelIndex, error);
}

bool findOnsetFrame(const std::string &filename, int64_t startFrame,
                    int channelIndex, double threshold, int64_t window,
                    int64_t &onset, std::string &error, int *sampleRate)
{
    onset = -1;
    const int64_t w = (window > 0) ? window : 64;
    std::vector<float> pcm;
    int rate = 0;
    if (!readAudioRegion(filename, startFrame, -1, channelIndex, pcm, rate,
                         error))
        return false;
    if (sampleRate) *sampleRate = rate;
    for (int64_t i = 0; i + w <= (int64_t)pcm.size(); ++i) {
        double sum = 0.0;
        for (int64_t k = 0; k < w; ++k)
            sum += (double)pcm[i + k] * (double)pcm[i + k];
        if (std::sqrt(sum / (double)w) >= threshold) {
            onset = startFrame + i;
            return true;
        }
    }
    return true;   // read fine, no onset: onset stays -1
}

AcousticMetrics analyzeWavFileRegion(const std::string &filename,
                                     int64_t startFrame, int64_t frameCount,
                                     int channelIndex, std::string &error)
{
    SF_INFO sfInfo;
    std::memset(&sfInfo, 0, sizeof(sfInfo));

    SNDFILE *infile = twSfOpenUtf8(filename, SFM_READ, &sfInfo);
    if (!infile) {
        error = std::string("Failed to open WAV file: ") + sf_strerror(nullptr);
        return AcousticMetrics{0, 0, 0, 0, 0, 0, 0};
    }

    // Validate region
    if (startFrame < 0 || startFrame >= sfInfo.frames) {
        error = "Start frame out of bounds";
        sf_close(infile);
        return AcousticMetrics{0, 0, 0, 0, 0, 0, 0};
    }

    // A channel the file does not have is an error, not an empty selection:
    // the loop below would skip every sample and report RMS 0 / peak 0, which
    // is indistinguishable from "the render came out silent".
    if (channelIndex >= sfInfo.channels) {
        error = "Channel index " + std::to_string(channelIndex)
              + " out of range (file has " + std::to_string(sfInfo.channels)
              + " channel(s))";
        sf_close(infile);
        return AcousticMetrics{0, 0, 0, 0, 0, 0, 0};
    }

    int64_t endFrame = (frameCount < 0)
                     ? (int64_t) sfInfo.frames
                     : std::min(startFrame + frameCount, (int64_t) sfInfo.frames);
    int64_t framesToRead = endFrame - startFrame;

    if (framesToRead <= 0) {
        error = "Invalid frame range";
        sf_close(infile);
        return AcousticMetrics{0, 0, 0, 0, 0, 0, 0};
    }

    // Seek to start position
    sf_seek(infile, startFrame, SEEK_SET);

    // Read audio data
    const int BUFFER_SIZE = 4096;
    std::vector<float> buffer(BUFFER_SIZE * sfInfo.channels);

    double sumSquares = 0.0;
    double peakAmp = 0.0;
    double minAmp = 0.0;
    double maxAmp = 0.0;
    int64_t samplesRead = 0;

    while (samplesRead < framesToRead) {
        int64_t toRead = std::min((int64_t)BUFFER_SIZE, framesToRead - samplesRead);
        sf_count_t nRead = sf_readf_float(infile, buffer.data(), toRead);

        if (nRead <= 0) break;

        // Process samples
        for (sf_count_t i = 0; i < nRead; ++i) {
            for (int ch = 0; ch < sfInfo.channels; ++ch) {
                float sample = buffer[i * sfInfo.channels + ch];

                // Skip if analyzing specific channel
                if (channelIndex >= 0 && ch != channelIndex) continue;

                // RMS energy
                sumSquares += sample * sample;

                // Amplitude bounds
                double absSample = std::abs((double)sample);
                peakAmp = (absSample > peakAmp) ? absSample : peakAmp;
                double dblSample = (double)sample;
                minAmp = (dblSample < minAmp) ? dblSample : minAmp;
                maxAmp = (dblSample > maxAmp) ? dblSample : maxAmp;
            }
        }

        samplesRead += nRead;
    }

    sf_close(infile);

    // Compute RMS
    int64_t channelsToCount = (channelIndex >= 0) ? 1 : sfInfo.channels;
    int64_t totalSamples = samplesRead * channelsToCount;
    double rmsEnergy = (totalSamples > 0) ? std::sqrt(sumSquares / totalSamples) : 0.0;

    return AcousticMetrics{
        rmsEnergy,
        peakAmp,
        minAmp,
        maxAmp,
        samplesRead,
        sfInfo.channels,
        sfInfo.samplerate
    };
}

bool compareWavChannels(const std::string &filename,
                        int64_t startFrame, int64_t frameCount,
                        int channelA, int channelB,
                        double &rmsA, double &rmsB, double &rmsDiff,
                        std::string &error)
{
    rmsA = rmsB = rmsDiff = 0.0;

    SF_INFO sfInfo;
    std::memset(&sfInfo, 0, sizeof(sfInfo));

    SNDFILE *infile = twSfOpenUtf8(filename, SFM_READ, &sfInfo);
    if (!infile) {
        error = std::string("Failed to open WAV file: ") + sf_strerror(nullptr);
        return false;
    }

    if (channelA < 0 || channelB < 0
        || channelA >= sfInfo.channels || channelB >= sfInfo.channels) {
        error = "Channel index out of range (file has "
              + std::to_string(sfInfo.channels) + " channel(s), asked for "
              + std::to_string(channelA) + " and " + std::to_string(channelB) + ")";
        sf_close(infile);
        return false;
    }
    if (channelA == channelB) {
        // Always trivially "the same": accepting it would let a case assert a
        // difference it cannot possibly observe.
        error = "channelA and channelB are the same channel";
        sf_close(infile);
        return false;
    }
    if (startFrame < 0 || startFrame >= sfInfo.frames) {
        error = "Start frame out of bounds";
        sf_close(infile);
        return false;
    }

    const int64_t endFrame = (frameCount < 0)
                           ? (int64_t) sfInfo.frames
                           : std::min(startFrame + frameCount, (int64_t) sfInfo.frames);
    const int64_t framesToRead = endFrame - startFrame;
    if (framesToRead <= 0) {
        error = "Invalid frame range";
        sf_close(infile);
        return false;
    }

    sf_seek(infile, startFrame, SEEK_SET);

    const int BUFFER_SIZE = 4096;
    std::vector<float> buffer((size_t)(BUFFER_SIZE * sfInfo.channels));

    double sumA = 0.0, sumB = 0.0, sumD = 0.0;
    int64_t framesRead = 0;

    while (framesRead < framesToRead) {
        int64_t toRead = std::min((int64_t) BUFFER_SIZE, framesToRead - framesRead);
        sf_count_t nRead = sf_readf_float(infile, buffer.data(), toRead);
        if (nRead <= 0) break;
        for (sf_count_t i = 0; i < nRead; ++i) {
            const double a = buffer[(size_t)(i * sfInfo.channels + channelA)];
            const double b = buffer[(size_t)(i * sfInfo.channels + channelB)];
            sumA += a * a;
            sumB += b * b;
            sumD += (a - b) * (a - b);
        }
        framesRead += nRead;
    }

    sf_close(infile);

    if (framesRead <= 0) {
        error = "Region held no frames";
        return false;
    }

    rmsA    = std::sqrt(sumA / (double) framesRead);
    rmsB    = std::sqrt(sumB / (double) framesRead);
    rmsDiff = std::sqrt(sumD / (double) framesRead);
    return true;
}

bool isEnergyInRange(const AcousticMetrics &metrics, double minRms, double maxRms)
{
    return metrics.rmsEnergy >= minRms && metrics.rmsEnergy <= maxRms;
}

bool isPeakInRange(const AcousticMetrics &metrics, double maxPeak)
{
    return metrics.peakAmplitude <= maxPeak;
}

double estimateFundamental(const std::string &filename,
                           int64_t startFrame, int64_t frameCount,
                           int channelIndex, std::string &error)
{
    SF_INFO sfInfo;
    std::memset(&sfInfo, 0, sizeof(sfInfo));

    SNDFILE *infile = twSfOpenUtf8(filename, SFM_READ, &sfInfo);
    if (!infile) {
        error = std::string("Failed to open WAV file: ") + sf_strerror(nullptr);
        return 0.0;
    }
    if (startFrame < 0 || startFrame >= sfInfo.frames) {
        error = "Start frame out of bounds";
        sf_close(infile);
        return 0.0;
    }

    int64_t endFrame = (frameCount < 0)
                     ? sfInfo.frames
                     : std::min(startFrame + frameCount, (int64_t) sfInfo.frames);
    int64_t framesToRead = endFrame - startFrame;
    if (framesToRead <= 0) {
        error = "Invalid frame range";
        sf_close(infile);
        return 0.0;
    }

    // Read the region into one mono track (mixed, or the requested channel).
    sf_seek(infile, startFrame, SEEK_SET);
    const int BUFFER_SIZE = 4096;
    std::vector<float> buffer(BUFFER_SIZE * sfInfo.channels);
    std::vector<double> mono;
    mono.reserve((size_t) framesToRead);

    int64_t framesRead = 0;
    while (framesRead < framesToRead) {
        int64_t toRead = std::min((int64_t) BUFFER_SIZE, framesToRead - framesRead);
        sf_count_t nRead = sf_readf_float(infile, buffer.data(), toRead);
        if (nRead <= 0) break;
        for (sf_count_t i = 0; i < nRead; ++i) {
            double v = 0.0;
            if (channelIndex >= 0 && channelIndex < sfInfo.channels) {
                v = buffer[i * sfInfo.channels + channelIndex];
            } else {
                for (int ch = 0; ch < sfInfo.channels; ++ch)
                    v += buffer[i * sfInfo.channels + ch];
                v /= sfInfo.channels;
            }
            mono.push_back(v);
        }
        framesRead += nRead;
    }
    sf_close(infile);

    if ((int64_t) mono.size() < 4) {
        error = "Region too short for pitch detection";
        return 0.0;
    }

    // Remove the mean: a DC offset biases every lag equally and can swamp the
    // periodic structure of an asymmetric waveform like a sawtooth.
    double mean = 0.0;
    for (double v : mono) mean += v;
    mean /= (double) mono.size();
    for (double &v : mono) v -= mean;

    // Lag search range: 40 Hz .. 4 kHz, clipped to what the region can support
    // (a lag beyond half the region gives too few overlapping samples to be
    // meaningful).
    const double rate = (double) sfInfo.samplerate;
    int64_t minLag = (int64_t) (rate / 4000.0);
    int64_t maxLag = (int64_t) (rate / 40.0);
    if (minLag < 2) minLag = 2;
    if (maxLag > (int64_t) mono.size() / 2) maxLag = (int64_t) mono.size() / 2;
    if (maxLag <= minLag) {
        error = "Region too short for the requested frequency range";
        return 0.0;
    }

    double energy = 0.0;
    for (double v : mono) energy += v * v;
    if (energy <= 1e-12) {
        error = "Region is silent";
        return 0.0;
    }

    // Plain autocorrelation, normalised by the zero-lag energy. The first
    // strong peak after the initial decay is the period.
    std::vector<double> corr((size_t) (maxLag + 1), 0.0);
    for (int64_t lag = minLag; lag <= maxLag; ++lag) {
        double sum = 0.0;
        int64_t n = (int64_t) mono.size() - lag;
        for (int64_t i = 0; i < n; ++i) sum += mono[(size_t) i] * mono[(size_t) (i + lag)];
        corr[(size_t) lag] = sum / (double) n;
    }

    double globalMax = 0.0;
    int64_t globalLag = 0;
    for (int64_t lag = minLag; lag <= maxLag; ++lag) {
        if (corr[(size_t) lag] > globalMax) { globalMax = corr[(size_t) lag]; globalLag = lag; }
    }
    if (globalLag <= 0 || globalMax <= 0.0) {
        error = "No periodicity found";
        return 0.0;
    }

    // Take the FIRST strong peak, not the tallest one. Autocorrelation peaks at
    // every MULTIPLE of the period, and for a sawtooth the 2x lag routinely
    // edges out the true one — which reports a transposed clip at its original
    // pitch (the classic octave error; measured exactly that on the +1200 cent
    // render). The first local maximum within 15% of the global one is the
    // period itself.
    int64_t bestLag = globalLag;
    for (int64_t lag = minLag + 1; lag < maxLag; ++lag) {
        if (corr[(size_t) lag] >= 0.85 * globalMax
            && corr[(size_t) lag] >= corr[(size_t) (lag - 1)]
            && corr[(size_t) lag] >= corr[(size_t) (lag + 1)]) {
            bestLag = lag;
            break;
        }
    }

    // Parabolic interpolation around the peak: the true period rarely lands on
    // an integer sample, and a whole-sample lag quantises badly at high pitches
    // (at 880 Hz one sample of lag is already ~1.8%).
    double refined = (double) bestLag;
    if (bestLag > minLag && bestLag < maxLag) {
        double y0 = corr[(size_t) (bestLag - 1)];
        double y1 = corr[(size_t) bestLag];
        double y2 = corr[(size_t) (bestLag + 1)];
        double denom = y0 - 2.0 * y1 + y2;
        if (std::abs(denom) > 1e-12) refined += 0.5 * (y0 - y2) / denom;
    }
    if (refined <= 0.0) {
        error = "No periodicity found";
        return 0.0;
    }
    return rate / refined;
}

PositionDecode decodePositionAt(const std::string &filename,
                                int64_t startFrame, int64_t frameCount,
                                int channelIndex, std::string &error)
{
    PositionDecode out;

    SF_INFO sfInfo;
    std::memset(&sfInfo, 0, sizeof(sfInfo));
    SNDFILE *infile = twSfOpenUtf8(filename, SFM_READ, &sfInfo);
    if (!infile) {
        error = std::string("Failed to open WAV file: ") + sf_strerror(nullptr);
        return out;
    }
    if (startFrame < 0) {
        error = "Start frame must not be negative";
        sf_close(infile);
        return out;
    }
    if (frameCount <= 0) {
        error = "Frame count must be positive";
        sf_close(infile);
        return out;
    }

    // Reading past the end is DELIBERATELY not an error: "nothing plays after
    // the fixture ends" is one of the things this verb exists to assert, and a
    // window entirely past the end must come back silent rather than refusing.
    if (startFrame >= sfInfo.frames) {
        sf_close(infile);
        out.silent = true;
        return out;
    }

    const int64_t endFrame = std::min(startFrame + frameCount,
                                      (int64_t) sfInfo.frames);
    const int64_t framesToRead = endFrame - startFrame;

    sf_seek(infile, startFrame, SEEK_SET);
    const int BUFFER_SIZE = 4096;
    std::vector<float> buffer((size_t)(BUFFER_SIZE * sfInfo.channels));
    std::vector<double> mono;
    mono.reserve((size_t) framesToRead);

    int64_t framesRead = 0;
    while (framesRead < framesToRead) {
        int64_t toRead = std::min((int64_t) BUFFER_SIZE, framesToRead - framesRead);
        sf_count_t nRead = sf_readf_float(infile, buffer.data(), toRead);
        if (nRead <= 0) break;
        for (sf_count_t i = 0; i < nRead; ++i) {
            double v = 0.0;
            if (channelIndex >= 0 && channelIndex < sfInfo.channels) {
                v = buffer[(size_t)(i * sfInfo.channels + channelIndex)];
            } else {
                for (int ch = 0; ch < sfInfo.channels; ++ch)
                    v += buffer[(size_t)(i * sfInfo.channels + ch)];
                v /= sfInfo.channels;
            }
            mono.push_back(v);
        }
        framesRead += nRead;
    }
    sf_close(infile);

    if (mono.empty()) {
        out.silent = true;
        return out;
    }

    const tw::poscode::Decode d =
        tw::poscode::decodeBuffer(mono.data(), (int64_t) mono.size());

    out.silent      = d.silent;
    out.confidence  = d.confidence;
    out.blockIndex  = (int) d.blockIndex;
    out.sourceFrame = d.sourceFrame;
    return out;
}


bool readAudioRegion(const std::string &filename, int64_t startFrame,
                     int64_t frameCount, int channelIndex,
                     std::vector<float> &out, int &sampleRate,
                     std::string &error)
{
    out.clear();
    sampleRate = 0;

    SF_INFO sfInfo;
    std::memset(&sfInfo, 0, sizeof(sfInfo));
    SNDFILE *infile = twSfOpenUtf8(filename, SFM_READ, &sfInfo);
    if (!infile) {
        error = std::string("Failed to open audio file: ") + sf_strerror(nullptr);
        return false;
    }
    sampleRate = sfInfo.samplerate;
    const int nch = sfInfo.channels > 0 ? sfInfo.channels : 1;

    if (startFrame < 0) startFrame = 0;
    if (startFrame >= sfInfo.frames) { sf_close(infile); return true; }
    int64_t want = (frameCount < 0) ? (sfInfo.frames - startFrame)
                                    : std::min<int64_t>(frameCount,
                                                        sfInfo.frames - startFrame);
    if (want <= 0) { sf_close(infile); return true; }
    if (channelIndex >= nch) {
        error = "Channel index out of range";
        sf_close(infile);
        return false;
    }
    if (sf_seek(infile, startFrame, SEEK_SET) < 0) {
        error = "Seek failed";
        sf_close(infile);
        return false;
    }

    out.reserve((std::size_t) want);
    std::vector<float> block((std::size_t) nch * 4096);
    int64_t remaining = want;
    while (remaining > 0) {
        const sf_count_t chunk = std::min<int64_t>(remaining, 4096);
        const sf_count_t got = sf_readf_float(infile, block.data(), chunk);
        if (got <= 0) break;
        for (sf_count_t i = 0; i < got; ++i) {
            if (channelIndex >= 0) {
                out.push_back(block[(std::size_t) (i * nch + channelIndex)]);
            } else {
                double acc = 0.0;
                for (int c = 0; c < nch; ++c)
                    acc += block[(std::size_t) (i * nch + c)];
                out.push_back((float) (acc / nch));
            }
        }
        remaining -= got;
    }
    sf_close(infile);
    return true;
}

double estimatePeriodFrames(const std::string &filename,
                            int64_t startFrame, int64_t frameCount,
                            int channelIndex, int64_t minLag, int64_t maxLag,
                            int &sampleRate, bool &onEdge, std::string &error)
{
    onEdge = false;
    std::vector<float> x;
    if (!readAudioRegion(filename, startFrame, frameCount, channelIndex, x, sampleRate, error))
        return 0.0;
    const int64_t n = (int64_t) x.size();
    if (minLag < 1 || maxLag <= minLag + 1 || maxLag >= n / 2) {
        error = "Lag range invalid for the region (need 1 <= minLag < maxLag - 1 < frames / 2)";
        return 0.0;
    }
    // Prefix sums of x^2 give every overlap's two energies in O(1).
    std::vector<double> e((size_t) n + 1, 0.0);
    for (int64_t i = 0; i < n; ++i) e[(size_t) i + 1] = e[(size_t) i] + (double) x[(size_t) i] * x[(size_t) i];
    std::vector<double> r((size_t) (maxLag - minLag + 1), 0.0);
    for (int64_t lag = minLag; lag <= maxLag; ++lag) {
        const int64_t m = n - lag;
        double sum = 0.0;
        for (int64_t i = 0; i < m; ++i) sum += (double) x[(size_t) i] * x[(size_t) (i + lag)];
        const double ea = e[(size_t) m] - e[0];
        const double eb = e[(size_t) n] - e[(size_t) lag];
        r[(size_t) (lag - minLag)] = (ea > 0.0 && eb > 0.0) ? sum / std::sqrt(ea * eb) : 0.0;
    }
    int64_t best = minLag;
    for (int64_t lag = minLag; lag <= maxLag; ++lag)
        if (r[(size_t) (lag - minLag)] > r[(size_t) (best - minLag)]) best = lag;
    if (r[(size_t) (best - minLag)] <= 0.0) {
        error = "No periodicity found in the lag range";
        return 0.0;
    }
    if (best == minLag || best == maxLag) {
        onEdge = true;
        return (double) best;
    }
    const double y0 = r[(size_t) (best - 1 - minLag)];
    const double y1 = r[(size_t) (best - minLag)];
    const double y2 = r[(size_t) (best + 1 - minLag)];
    const double denom = y0 - 2.0 * y1 + y2;
    double refined = (double) best;
    if (std::abs(denom) > 1e-15) refined += 0.5 * (y0 - y2) / denom;
    return refined;
}

}  // namespace audio
