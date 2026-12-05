#ifndef _SDRUMAUDIO_H_
#define _SDRUMAUDIO_H_

// sdrumaudio.h — the DRUM KIT FROM A FOLDER planner's AUDIO FALLBACK (QBX-351,
// stage 2): what a one-shot SOUNDS like, for the files whose NAME does not
// settle a role (sdrumkitmap.h: unclassified, or ambiguous between roles).
//
// PURE: samples in, a few numbers and a family out. No file is opened here;
// map-drum-folder's scan decodes each file with twSampleSource (the decoder
// the sampler plays through) and hands the samples over, and drumaudio_test
// drives everything below over SYNTHESISED hits (the author's legal rule of
// 2026-12-03: no third-party sound in the tree).
//
// THE FEATURES (analyseAudio), all measured from the onset (the first 5 ms
// window within 20 dB of the loudest):
//   centroid   the power spectrum's centre of mass over the first 150 ms, Hz;
//   low        the share of that power below 150 Hz (a kick's or floor tom's
//              fundamental);
//   body       the share below 400 Hz (any drum's fundamental, a snare's too);
//   high       the share above 5 kHz (a hat's or cymbal's sizzle);
//   flatness   the spectrum's geometric over its arithmetic mean, 200 Hz up to
//              16 kHz: near 1 for noise, near 0 for a tone ("noisiness");
//   decay      seconds from the peak to 30 dB below it; when the file stops
//              first, extrapolated from the slope of what it holds;
//   pitch      the strongest spectral peak from 30 to 400 Hz, 80 ms after the
//              onset (the body, after a kick's sweep); 0 = none.
//
// THE RULES (classifyAudio), one per family, first match wins:
//   hit    decay >= 8 s: a sound that holds its level is no drum -> none;
//   metal  high >= 0.50 and body <= 0.02: a hat or a cymbal, told apart by
//          decay: closed hat below 0.25 s, open hat below 1.2 s, else a
//          cymbal (placed as a crash);
//   drum   body >= 0.80 and flatness <= 0.10: a tonal body, told apart by
//          pitch: a kick below 76 Hz, a tom from there up;
//   snare  body >= 0.02 and flatness >= 0.15: a body under noise;
//   else   none: the file stays unclassified.
// The thresholds are the stage-2 design measured on a development set; the
// accuracy the PR states is measured on a held-out set of the same families
// (drumaudio_test prints both, with their confusion matrices).

#include "app/objects/sampler/sdrumkitmap.h"

#include <QString>

namespace sdrumkit {

struct AudioFeatures {
    bool   valid    = false;  // false: too short or silent
    double centroid = 0.0;    // Hz
    double low      = 0.0;    // 0..1
    double body     = 0.0;    // 0..1
    double high     = 0.0;    // 0..1
    double flatness = 0.0;    // 0..1
    double decay    = 0.0;    // seconds
    double pitch    = 0.0;    // Hz, 0 = none
};

// mono: `frames` samples at `rate` (a mix of the channels; the scan averages
// them). Pure.
AudioFeatures analyseAudio( const float *mono, int frames, int rate );

// The families classifyAudio tells apart: Kick, Snare, ClosedHat, OpenHat,
// Crash (any cymbal), Tom; None when no rule matches.
Role classifyAudio( const AudioFeatures &f );

// The METAL rule's closed/open boundary: a hat whose decay to -30 dB is
// shorter than this is closed. classifyAudio and hatByDecay share it.
constexpr double kClosedHatMaxDecay = 0.25;   // seconds

// QBX-366: a file whose NAME already says hat, and nothing more (no open,
// closed or pedal), is split by its decay alone: ClosedHat below
// kClosedHatMaxDecay, OpenHat from there up (however long: the name said hat,
// so a long one is an open hat, not a cymbal). None when the analysis is not
// valid. Pure.
Role hatByDecay( const AudioFeatures &f );

// "centroid=2100Hz;low=0.12;body=0.30;high=0.40;flat=0.31;decay=0.18s;pitch=185Hz",
// the report's `features=` field.
QString featuresText( const AudioFeatures &f );

}  // namespace sdrumkit

#endif
