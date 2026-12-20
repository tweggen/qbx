// THE DRUM-KIT AUDIO FALLBACK TEST (QBX-351, stage 2): what a one-shot sounds
// like (app/objects/sampler/sdrumaudio.h) and how the planner uses it
// (sdrumkitmap.h, Options::audio / audioBelow), driven as the pure functions
// they are.
//
// EVERY SOUND BELOW IS SYNTHESISED (drumsynth.h) and every name invented (the
// author's legal rule of 2026-12-03): no recording, no third-party sample, no
// name of a pack, vendor or machine.
//
// THE MEASUREMENT: drumsynth::set() draws hits of six families (kick, snare,
// closed hat, open hat, cymbal, tom) with every parameter varied over a range
// per family. The classifier's thresholds were set on the DEVELOPMENT set
// (seed 1001, 50 per family); the number the PR states is the HELD-OUT set's
// (seed 2002, 100 per family), measured once, printed below with its
// confusion matrix. The floors this test enforces sit under the measured
// numbers to catch a regression (or a sabotaged rule); they are not the
// claim. Synthesised hits are cleaner than recordings, so the number is an
// upper bound for real kits: the hand check with a real kit is in the PR.

#include "app/objects/sampler/sdrumaudio.h"
#include "app/objects/sampler/sdrumkitmap.h"

#include "drumsynth.h"

#include <QString>
#include <QStringList>
#include <cmath>
#include <cstdio>

using namespace sdrumkit;

static int gFailures = 0;

static void check( bool cond, const QString &what )
{
    std::printf( "%s %s\n", cond ? "PASS" : "FAIL", what.toLocal8Bit().constData() );
    if( !cond ) ++gFailures;
}

static Role expected( drumsynth::Family f )
{
    switch( f ) {
    case drumsynth::Family::Kick:      return Role::Kick;
    case drumsynth::Family::Snare:     return Role::Snare;
    case drumsynth::Family::ClosedHat: return Role::ClosedHat;
    case drumsynth::Family::OpenHat:   return Role::OpenHat;
    case drumsynth::Family::Cymbal:    return Role::Crash;
    case drumsynth::Family::Tom:       return Role::Tom;
    }
    return Role::None;
}

static const Role kColumns[] = { Role::Kick, Role::Snare, Role::ClosedHat, Role::OpenHat,
                                 Role::Crash, Role::Tom, Role::None };

// Classifies a whole set; prints the accuracy and the confusion matrix (rows:
// what was synthesised; columns: what the audio said); returns the recall
// per family and the overall accuracy.
static double measure( const char *label, uint32_t seed, int perFamily, double recall[6] )
{
    const std::vector<drumsynth::Hit> hits = drumsynth::set( seed, perFamily );
    int m[6][7] = {};
    int ok      = 0;
    for( const drumsynth::Hit &h : hits ) {
        const AudioFeatures f = analyseAudio( h.x.data(), (int)h.x.size(), h.rate );
        const Role          r = classifyAudio( f );
        int c = 6;
        for( int j = 0; j < 7; ++j )
            if( kColumns[j] == r ) c = j;
        m[(int)h.family][c]++;
        if( r == expected( h.family ) ) ++ok;
        else
            std::printf( "  miss %s -> %s: %s | %s\n", drumsynth::familyName( h.family ),
                         roleName( r ).toLocal8Bit().constData(),
                         featuresText( f ).toLocal8Bit().constData(), h.params.c_str() );
    }
    const double acc = (double)ok / (double)hits.size();
    std::printf( "%s (seed %u, %d per family): %d/%zu = %.1f%%\n", label, seed, perFamily, ok,
                 hits.size(), 100.0 * acc );
    std::printf( "  %-11s %5s %5s %5s %5s %5s %5s %5s\n", "", "kick", "snare", "c-hat", "o-hat",
                 "crash", "tom", "none" );
    for( int i = 0; i < 6; ++i ) {
        std::printf( "  %-11s", drumsynth::familyName( drumsynth::kFamilies[i] ) );
        for( int j = 0; j < 7; ++j ) std::printf( " %5d", m[i][j] );
        std::printf( "\n" );
        recall[i] = (double)m[i][i] / (double)perFamily;
    }
    return acc;
}

// ============================================================ accuracy ====

static void accuracy()
{
    double dev[6], held[6];
    measure( "development set", 1001, 50, dev );
    const double acc = measure( "HELD-OUT set", 2002, 100, held );
    check( acc >= 0.95, QStringLiteral( "held-out accuracy %1% >= 95%" ).arg( 100.0 * acc, 0, 'f', 1 ) );
    // Each FAMILY's rule on its own: a sabotaged rule drops its family.
    for( int i = 0; i < 6; ++i )
        check( held[i] >= 0.90,
               QStringLiteral( "held-out recall of %1: %2% >= 90%" )
                   .arg( QString::fromLatin1( drumsynth::familyName( drumsynth::kFamilies[i] ) ) )
                   .arg( 100.0 * held[i], 0, 'f', 1 ) );
}

// ============================================================ features ====

static std::vector<float> sine( double hz, double seconds, double decayPerSec, int rate = 48000 )
{
    std::vector<float> x( (size_t)( seconds * rate ) );
    for( size_t i = 0; i < x.size(); ++i ) {
        const double t = (double)i / rate;
        x[i] = (float)( 0.8 * std::sin( 6.283185307179586 * hz * t ) * std::exp( -t * decayPerSec ) );
    }
    return x;
}

static void features()
{
    // Nothing to hear: not valid, no role.
    const std::vector<float> silence( 48000, 0.0f );
    const AudioFeatures s = analyseAudio( silence.data(), (int)silence.size(), 48000 );
    check( !s.valid && classifyAudio( s ) == Role::None, QStringLiteral( "silence is no hit" ) );
    const std::vector<float> blip = sine( 100.0, 0.005, 0.0 );
    check( !analyseAudio( blip.data(), (int)blip.size(), 48000 ).valid,
           QStringLiteral( "5 ms is too short to analyse" ) );
    check( !analyseAudio( nullptr, 1000, 48000 ).valid, QStringLiteral( "no samples, no analysis" ) );

    // PITCH: a decaying 100 Hz sine reads 100 Hz, and a 60 Hz one 60.
    const std::vector<float> s100 = sine( 100.0, 0.6, 6.0 );
    const AudioFeatures f100 = analyseAudio( s100.data(), (int)s100.size(), 48000 );
    check( std::fabs( f100.pitch - 100.0 ) < 2.0,
           QStringLiteral( "a 100 Hz body reads %1 Hz" ).arg( f100.pitch ) );
    check( classifyAudio( f100 ) == Role::Tom, QStringLiteral( "a 100 Hz body is a tom" ) );
    const std::vector<float> s60 = sine( 60.0, 0.6, 8.0, 44100 );
    const AudioFeatures f60 = analyseAudio( s60.data(), (int)s60.size(), 44100 );
    check( std::fabs( f60.pitch - 60.0 ) < 2.0, QStringLiteral( "a 60 Hz body reads %1 Hz" ).arg( f60.pitch ) );
    check( classifyAudio( f60 ) == Role::Kick, QStringLiteral( "a 60 Hz body is a kick" ) );

    // DECAY: exp(-k t) falls 30 dB in 3.454/k seconds; measured by reaching
    // it, and by the slope when the file stops first.
    const std::vector<float> d10 = sine( 200.0, 1.0, 10.0 );
    const double dec10 = analyseAudio( d10.data(), (int)d10.size(), 48000 ).decay;
    check( std::fabs( dec10 - 0.345 ) < 0.03, QStringLiteral( "decay of exp(-10t): %1 s ~ 0.345" ).arg( dec10 ) );
    const std::vector<float> d2 = sine( 200.0, 0.5, 2.0 );   // -8.7 dB at the end
    const double dec2 = analyseAudio( d2.data(), (int)d2.size(), 48000 ).decay;
    check( std::fabs( dec2 - 1.727 ) < 0.2,
           QStringLiteral( "decay of exp(-2t) cut at 0.5 s, extrapolated: %1 s ~ 1.73" ).arg( dec2 ) );

    // A SUSTAINED sound is no hit, whatever its spectrum.
    drumsynth::Rng r{ 7 };
    std::vector<float> noise( 48000 );
    for( float &v : noise ) v = (float)( 0.5 * r.noise() );
    const AudioFeatures fn = analyseAudio( noise.data(), (int)noise.size(), 48000 );
    check( fn.valid && fn.decay >= 8.0 && classifyAudio( fn ) == Role::None,
           QStringLiteral( "steady noise is no drum (%1)" ).arg( featuresText( fn ) ) );
}

// ======================================================= the planner ====

static Input heard( const char *path, Role audio, double pitch = 0.0, double seconds = 0.5 )
{
    Input in;
    in.relPath  = QString::fromUtf8( path );
    in.seconds  = seconds;
    in.analysed = true;
    in.audio    = audio;
    in.pitch    = pitch;
    in.features = QStringLiteral( "test" );
    return in;
}

static const PlanZone *zoneOf( const Plan &p, const QString &file )
{
    for( const PlanZone &z : p.zones )
        for( const PlanLayer &l : z.layers )
            if( l.relPath == file ) return &z;
    return nullptr;
}

static void lands( const Plan &p, const char *file, int key, Role role, bool byAudio )
{
    const PlanZone *z = zoneOf( p, QString::fromUtf8( file ) );
    check( z && z->key == key && z->role == role && z->byAudio == byAudio,
           QStringLiteral( "%1 on key %2 as %3%4 (got key %5, %6%7)" )
               .arg( QString::fromUtf8( file ) ).arg( key ).arg( roleName( role ) )
               .arg( byAudio ? QStringLiteral( ", by audio" ) : QString() )
               .arg( z ? z->key : -1 ).arg( z ? roleName( z->role ) : QStringLiteral( "none" ) )
               .arg( z && z->byAudio ? QStringLiteral( ", by audio" ) : QString() ) );
}

static void planner()
{
    // A NAME THAT CLASSIFIES IS NEVER OVERRIDDEN: every confidence a name can
    // have (a word 1.0, an abbreviation 0.8, a generic hat 0.7, from the
    // folder x0.75, down to 0.525), each heard as something else.
    {
        const Plan p = plan( { heard( "My Kit/Kick Round.wav", Role::Snare ),
                               heard( "My Kit/SD 3.wav", Role::Kick ),
                               heard( "My Kit/Hat Thin.wav", Role::Crash ),
                               heard( "My Kit/Claps/Whatever.wav", Role::Tom ),
                               heard( "My Kit/Hats/Thing.wav", Role::Kick ) },
                             Options{} );
        lands( p, "My Kit/Kick Round.wav", 36, Role::Kick, false );
        lands( p, "My Kit/SD 3.wav", 38, Role::Snare, false );
        lands( p, "My Kit/Hat Thin.wav", 42, Role::ClosedHat, false );
        lands( p, "My Kit/Claps/Whatever.wav", 39, Role::Clap, false );
        // a second closed hat: near 42, the lower of two equally near (QBX-381),
        // off the tom keys 41 and 43 (QBX-392): 40
        lands( p, "My Kit/Hats/Thing.wav", 40, Role::ClosedHat, false );
        check( p.byAudio == 0, QStringLiteral( "no file by audio (got %1)" ).arg( p.byAudio ) );
        check( !p.report.join( QLatin1Char( '\n' ) ).contains( QLatin1String( "|by-audio|" ) ),
               QStringLiteral( "no report line says by-audio" ) );
    }

    // AN UNCLASSIFIED NAME takes its sound's role, on that role's key; its
    // line carries the appended fields, the summary counts it.
    {
        const Plan p = plan( { heard( "Takes/Thing A.wav", Role::Kick ),
                               heard( "Takes/Thing B.wav", Role::Snare ),
                               heard( "Takes/Thing C.wav", Role::ClosedHat ),
                               heard( "Takes/Thing D.wav", Role::OpenHat ),
                               heard( "Takes/Thing E.wav", Role::Crash ),
                               heard( "Takes/Thing F.wav", Role::Tom ),
                               heard( "Takes/Thing G.wav", Role::None ) },
                             Options{} );
        lands( p, "Takes/Thing A.wav", 36, Role::Kick, true );
        lands( p, "Takes/Thing B.wav", 38, Role::Snare, true );
        lands( p, "Takes/Thing C.wav", 42, Role::ClosedHat, true );
        lands( p, "Takes/Thing D.wav", 46, Role::OpenHat, true );
        lands( p, "Takes/Thing E.wav", 49, Role::Crash, true );
        lands( p, "Takes/Thing F.wav", 41, Role::Tom, true );   // the only tom: 41 (QBX-381)
        lands( p, "Takes/Thing G.wav", 82, Role::None, false );
        check( p.byAudio == 6 && p.unclassified == 1,
               QStringLiteral( "6 by audio, 1 unclassified (got %1, %2)" ).arg( p.byAudio ).arg( p.unclassified ) );
        check( p.report.value( 0 ).endsWith( QLatin1String( "|skipped=0|by-audio=6|split-by-sound=0" ) ),
               QStringLiteral( "the summary APPENDS by-audio: %1" ).arg( p.report.value( 0 ) ) );
        check( p.report.contains( QStringLiteral( "key=38|role=snare|file=Takes/Thing B.wav|layer=1/1|"
                                                  "vel=1-127|rr=0|choke=0|by-audio|features=test" ) ),
               QStringLiteral( "the snare's line ends in |by-audio|features=" ) );
        check( p.report.contains( QStringLiteral( "key=82|role=-|file=Takes/Thing G.wav|layer=1/1|"
                                                  "vel=1-127|rr=0|choke=0|unclassified" ) ),
               QStringLiteral( "the unheard file's line is stage 1's" ) );

        Options off;
        off.audio = false;
        const Plan q = plan( { heard( "Takes/Thing A.wav", Role::Kick ) }, off );
        lands( q, "Takes/Thing A.wav", 82, Role::None, false );
    }

    // NUMBERED UNNAMED FILES are no variants: each its own zone.
    {
        const Plan p = plan( { heard( "Raw/01.wav", Role::Kick ), heard( "Raw/02.wav", Role::Kick ) },
                             Options{} );
        lands( p, "Raw/01.wav", 36, Role::Kick, true );
        lands( p, "Raw/02.wav", 35, Role::Kick, true );
    }

    // AN AMBIGUOUS NAME takes its sound's role only among its candidates.
    {
        const Plan p = plan( { heard( "Mix/Kick Snare Layer.wav", Role::Snare ),
                               heard( "Mix/Snare Kick Stack.wav", Role::ClosedHat ) },
                             Options{} );
        lands( p, "Mix/Kick Snare Layer.wav", 38, Role::Snare, true );
        const PlanZone *z = zoneOf( p, QStringLiteral( "Mix/Snare Kick Stack.wav" ) );
        check( z && z->ambiguous && !z->byAudio && z->key == 82,
               QStringLiteral( "a hat heard in a kick/snare name stays ambiguous on 82" ) );
        check( p.report.join( QLatin1Char( '\n' ) ).contains( QLatin1String( "|by-audio|features=test|name-ambiguous=kick/snare" ) ),
               QStringLiteral( "the line says the name was ambiguous" ) );
    }

    // NOT A ONE-SHOT stays not a one-shot, whatever it sounds like.
    {
        Options o;
        o.maxSeconds = 2.0;
        const Plan p = plan( { heard( "Long/Thing.wav", Role::Kick, 0.0, 3.0 ),
                               heard( "Long/Beat Loop.wav", Role::Kick ) },
                             o );
        check( p.zones.isEmpty() && p.notOneShot == 2 && p.byAudio == 0,
               QStringLiteral( "a long file and a loop are not one-shots (zones %1, not-one-shot %2)" )
                   .arg( p.zones.size() ).arg( p.notOneShot ) );
    }

    // TOMS BY SOUND keep the role tom and are PACKED by pitch on the tom
    // keys 41 43 45 47 48, lowest on 41 (QBX-381; they used to be spread
    // over 41..50 and renamed by rung).
    {
        const Plan p = plan( { heard( "T/A.wav", Role::Tom, 200.0 ), heard( "T/B.wav", Role::Tom, 90.0 ),
                               heard( "T/C.wav", Role::Tom, 130.0 ) },
                             Options{} );
        lands( p, "T/B.wav", 41, Role::Tom, true );
        lands( p, "T/C.wav", 43, Role::Tom, true );
        lands( p, "T/A.wav", 45, Role::Tom, true );
        const Plan two = plan( { heard( "T/A.wav", Role::Tom, 200.0 ), heard( "T/B.wav", Role::Tom, 90.0 ) },
                               Options{} );
        lands( two, "T/B.wav", 41, Role::Tom, true );
        lands( two, "T/A.wav", 43, Role::Tom, true );
    }
}

// ================================================ a hat name, split by decay ====
// QBX-366 (the author, 2026-12-05): a name that says only HAT keeps the hat
// role, and its decay decides closed or open. A name that says open, closed
// or pedal wins over the sound.

static Input hatHeard( const char *path, Role hat, Role audio = Role::None )
{
    Input in = heard( path, audio );
    in.hat   = hat;
    return in;
}

static void hatSplit()
{
    // The boundary is classifyAudio's own.
    {
        AudioFeatures f;
        f.valid = true;
        f.decay = kClosedHatMaxDecay - 0.01;
        check( hatByDecay( f ) == Role::ClosedHat, QStringLiteral( "just below the boundary: closed" ) );
        f.decay = kClosedHatMaxDecay;
        check( hatByDecay( f ) == Role::OpenHat, QStringLiteral( "at the boundary: open" ) );
        f.decay = 3.0;
        check( hatByDecay( f ) == Role::OpenHat, QStringLiteral( "a long hat is an open hat, not a cymbal" ) );
        f.valid = false;
        check( hatByDecay( f ) == Role::None, QStringLiteral( "no analysis, no split" ) );
    }
    // Generic hat names, each heard long or short.
    {
        const Plan p = plan( { hatHeard( "Kit/Hat 01.wav", Role::OpenHat ),
                               hatHeard( "Kit/Hat 02.wav", Role::ClosedHat ) },
                             Options{} );
        lands( p, "Kit/Hat 01.wav", 46, Role::OpenHat, false );
        lands( p, "Kit/Hat 02.wav", 42, Role::ClosedHat, false );
        check( p.splitBySound == 2 && p.byAudio == 0,
               QStringLiteral( "2 split by sound, 0 by audio (got %1, %2)" ).arg( p.splitBySound ).arg( p.byAudio ) );
        check( p.report.value( 0 ).endsWith( QLatin1String( "|by-audio=0|split-by-sound=2" ) ),
               QStringLiteral( "the summary APPENDS split-by-sound: %1" ).arg( p.report.value( 0 ) ) );
        check( p.report.contains( QStringLiteral( "key=46|role=open-hat|file=Kit/Hat 01.wav|layer=1/1|"
                                                  "vel=1-127|rr=0|choke=1|by=hat|split-by-sound|features=test" ) ),
               QStringLiteral( "the open line keeps by=hat and appends split-by-sound" ) );
    }
    // The abbreviation, and a folder that says hat over a numbered file.
    {
        const Plan p = plan( { hatHeard( "Kit/HH 2.wav", Role::OpenHat ),
                               hatHeard( "Hats/01.wav", Role::ClosedHat ) },
                             Options{} );
        lands( p, "Kit/HH 2.wav", 46, Role::OpenHat, false );
        lands( p, "Hats/01.wav", 42, Role::ClosedHat, false );
    }
    // Two generic hats of one round-robin set that both sound closed stay
    // one group; two PLAIN-numbered ones are two sounds (QBX-381).
    {
        const Plan p = plan( { hatHeard( "Kit/Hat rr1.wav", Role::ClosedHat ),
                               hatHeard( "Kit/Hat rr2.wav", Role::ClosedHat ) },
                             Options{} );
        const PlanZone *z = zoneOf( p, QStringLiteral( "Kit/Hat rr2.wav" ) );
        check( z && z->key == 42 && z->layers.size() == 2 && z->layers[0].rrGroup == 1,
               QStringLiteral( "two closed-sounding rr hats: one zone on 42, round robin" ) );
        const Plan q = plan( { hatHeard( "Kit/Hat 01.wav", Role::ClosedHat ),
                               hatHeard( "Kit/Hat 02.wav", Role::ClosedHat ) },
                             Options{} );
        lands( q, "Kit/Hat 01.wav", 42, Role::ClosedHat, false );
        lands( q, "Kit/Hat 02.wav", 40, Role::ClosedHat, false );   // 41 is a tom key (QBX-392)
    }
    // A name that says open, closed or pedal wins over the sound.
    {
        const Plan p = plan( { hatHeard( "Kit/Open Hat.wav", Role::ClosedHat ),
                               hatHeard( "Kit/Closed Hat.wav", Role::OpenHat ),
                               hatHeard( "Kit/Pedal Hat.wav", Role::OpenHat ) },
                             Options{} );
        lands( p, "Kit/Open Hat.wav", 46, Role::OpenHat, false );
        lands( p, "Kit/Closed Hat.wav", 42, Role::ClosedHat, false );
        lands( p, "Kit/Pedal Hat.wav", 44, Role::PedalHat, false );
        check( p.splitBySound == 0, QStringLiteral( "no explicit name is split (got %1)" ).arg( p.splitBySound ) );
        check( !p.report.join( QLatin1Char( '\n' ) ).contains( QLatin1String( "split-by-sound|" ) ),
               QStringLiteral( "no line says split-by-sound" ) );
    }
    // ...and so does an abbreviation that says which hat.
    {
        const Plan p = plan( { hatHeard( "Kit/OH 3.wav", Role::ClosedHat ),
                               hatHeard( "Kit/CH 1.wav", Role::OpenHat ) },
                             Options{} );
        lands( p, "Kit/OH 3.wav", 46, Role::OpenHat, false );
        lands( p, "Kit/CH 1.wav", 42, Role::ClosedHat, false );
        check( p.splitBySound == 0, QStringLiteral( "no abbreviation is split (got %1)" ).arg( p.splitBySound ) );
    }
    // audio off: the name alone, a generic hat is closed.
    {
        Options off;
        off.audio = false;
        const Plan p = plan( { hatHeard( "Kit/Hat 01.wav", Role::OpenHat ) }, off );
        lands( p, "Kit/Hat 01.wav", 42, Role::ClosedHat, false );
        check( p.splitBySound == 0, QStringLiteral( "audio off splits nothing" ) );
    }
    // Not analysed (no hat role): the name alone.
    {
        const Plan p = plan( { hatHeard( "Kit/Hat 01.wav", Role::None ) }, Options{} );
        lands( p, "Kit/Hat 01.wav", 42, Role::ClosedHat, false );
    }
}

// ================================================ sound to key, end to end ====

static void endToEnd()
{
    // One hit of each family, from the held-out generator, unnamed: analysed
    // and planned, each lands on its family's key.
    drumsynth::Rng r{ 4242 };
    QVector<Input> in;
    const char *names[] = { "Sound A.wav", "Sound B.wav", "Sound C.wav",
                            "Sound D.wav", "Sound E.wav", "Sound F.wav" };
    for( int i = 0; i < 6; ++i ) {
        const drumsynth::Hit h = drumsynth::make( drumsynth::kFamilies[i], r );
        const AudioFeatures  f = analyseAudio( h.x.data(), (int)h.x.size(), h.rate );
        Input x;
        x.relPath  = QStringLiteral( "Unnamed/" ) + QString::fromLatin1( names[i] );
        x.seconds  = (double)h.x.size() / h.rate;
        x.analysed = f.valid;
        x.audio    = classifyAudio( f );
        x.pitch    = f.pitch;
        x.features = featuresText( f );
        in << x;
    }
    const Plan p = plan( in, Options{} );
    lands( p, "Unnamed/Sound A.wav", 36, Role::Kick, true );
    lands( p, "Unnamed/Sound B.wav", 38, Role::Snare, true );
    lands( p, "Unnamed/Sound C.wav", 42, Role::ClosedHat, true );
    lands( p, "Unnamed/Sound D.wav", 46, Role::OpenHat, true );
    lands( p, "Unnamed/Sound E.wav", 49, Role::Crash, true );
    lands( p, "Unnamed/Sound F.wav", 41, Role::Tom, true );
    for( const QString &l : p.report ) std::printf( "  %s\n", l.toLocal8Bit().constData() );
}

// This test's main(): run as `smaragd --unit-test drumaudio_test` (QBX-471),
// registered by smaragd_unit_test() in main/CMakeLists.txt.
int smaragdUnitTest_drumaudio_test( int /*argc*/, char ** /*argv*/ )
{
    accuracy();
    features();
    planner();
    hatSplit();
    endToEnd();
    std::printf( "%s: %d failure(s)\n", gFailures ? "FAILED" : "OK", gFailures );
    return gFailures ? 1 : 0;
}
