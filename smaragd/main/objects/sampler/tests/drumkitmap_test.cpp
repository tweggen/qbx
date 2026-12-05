// THE DRUM-KIT PLANNER TEST (QBX-351, stage 1): map-drum-folder's classifier
// and its variant, overflow and free-key rules (app/objects/sampler/
// sdrumkitmap.h), driven as the pure function they are.
//
// EVERY NAME BELOW IS INVENTED (the author's legal rule of 2026-12-03): generic
// drum words in made-up folders, never a name copied from a real pack, vendor
// or machine.
//
// WHY A UNIT TEST BESIDE THE .qxa: the case (sampler_drum_map) maps ONE
// generated folder, and one folder cannot hold every GM role the vocabulary
// claims, every ambiguity rule and every overflow path at once. Each section
// below isolates one rule; the sabotage of each family's rule and each variant
// rule is recorded in the PR (QBX-351) with the check that caught it.

#include "app/objects/sampler/sdrumkitmap.h"

#include <QString>
#include <QStringList>
#include <cstdio>

using namespace sdrumkit;

static int gFailures = 0;

static void check( bool cond, const QString &what )
{
    std::printf( "%s %s\n", cond ? "PASS" : "FAIL", what.toLocal8Bit().constData() );
    if( !cond ) ++gFailures;
}

static Classification one( const QString &path, const QStringList &folder = {} )
{
    return classify( path, FolderContext::of( folder.isEmpty() ? QStringList{ path } : folder ) );
}

// The role a name gets, and the key a folder of that one file maps it to.
static void role( const char *path, Role want, int key )
{
    const QString p = QString::fromUtf8( path );
    const Classification c = one( p );
    check( c.role == want && !c.ambiguous,
           QStringLiteral( "%1 is %2 (got %3%4, by %5)" )
               .arg( p, roleName( want ), roleName( c.role ),
                     c.ambiguous ? QStringLiteral( ", ambiguous" ) : QString(), c.by ) );
    const Plan pl = plan( { Input{ p, 0.5 } }, Options{} );
    const int got = pl.zones.isEmpty() ? -1 : pl.zones.first().key;
    check( got == key, QStringLiteral( "%1 lands on key %2 (got %3)" ).arg( p ).arg( key ).arg( got ) );
}

static void ambiguous( const char *path, const QStringList &folder, const QString &candidates )
{
    const QString p = QString::fromUtf8( path );
    const Classification c = one( p, folder );
    check( c.ambiguous && c.role == Role::None &&
               c.candidates.join( QLatin1Char( '/' ) ) == candidates,
           QStringLiteral( "%1 is AMBIGUOUS %2 (got role %3, ambiguous %4, candidates %5, by %6)" )
               .arg( p, candidates, roleName( c.role ) )
               .arg( c.ambiguous ).arg( c.candidates.join( QLatin1Char( '/' ) ), c.by ) );
}

static Plan planOf( const QStringList &paths, double seconds = 0.5 )
{
    QVector<Input> in;
    for( const QString &p : paths ) in << Input{ p, seconds };
    return plan( in, Options{} );
}

static const PlanZone *zoneOn( const Plan &p, int key )
{
    for( const PlanZone &z : p.zones )
        if( z.key == key ) return &z;
    return nullptr;
}

static QString layersText( const PlanZone *z )
{
    if( !z ) return QStringLiteral( "<no zone>" );
    QStringList s;
    for( const PlanLayer &l : z->layers )
        s << QStringLiteral( "%1 %2-%3 rr%4" ).arg( l.relPath ).arg( l.velLo ).arg( l.velHi ).arg( l.rrGroup );
    return s.join( QStringLiteral( "; " ) );
}

int main()
{
    // ================================================================ tokens
    std::printf( "=== tokens ===\n" );
    check( tokens( "ClosedHat01" ) == QStringList( { "closed", "hat", "01" } ), "ClosedHat01 -> closed hat 01" );
    check( tokens( "HHClosed" ) == QStringList( { "hh", "closed" } ), "HHClosed -> hh closed" );
    check( tokens( "kick_v3" ) == QStringList( { "kick", "v", "3" } ), "kick_v3 -> kick v 3" );
    check( tokens( "BD-01 (soft)" ) == QStringList( { "bd", "01", "soft" } ), "BD-01 (soft) -> bd 01 soft" );

    // ======================================================= every GM role
    std::printf( "=== roles: each family, full word and abbreviation ===\n" );
    role( "My Kit/Kick 01.wav", Role::Kick, 36 );
    role( "My Kit/BD Punch.wav", Role::Kick, 36 );
    role( "My Kit/Bass Drum.wav", Role::Kick, 36 );
    role( "My Kit/Rimshot.wav", Role::SideStick, 37 );
    role( "My Kit/Side Stick.wav", Role::SideStick, 37 );
    role( "My Kit/Snare Tight.wav", Role::Snare, 38 );
    role( "My Kit/SD 3.wav", Role::Snare, 38 );
    role( "My Kit/Clap.wav", Role::Clap, 39 );
    role( "My Kit/CP 02.wav", Role::Clap, 39 );
    role( "My Kit/HandClap.wav", Role::Clap, 39 );
    role( "My Kit/Closed Hat.wav", Role::ClosedHat, 42 );
    role( "My Kit/CH.wav", Role::ClosedHat, 42 );
    role( "My Kit/HiHat Closed.wav", Role::ClosedHat, 42 );
    role( "My Kit/Hat.wav", Role::ClosedHat, 42 );
    role( "My Kit/Pedal Hat.wav", Role::PedalHat, 44 );
    role( "My Kit/Foot HH.wav", Role::PedalHat, 44 );
    role( "My Kit/PHH.wav", Role::PedalHat, 44 );
    role( "My Kit/Open Hat.wav", Role::OpenHat, 46 );
    role( "My Kit/OH 01.wav", Role::OpenHat, 46 );
    role( "My Kit/HH Open.wav", Role::OpenHat, 46 );
    role( "My Kit/Hats/Open 01.wav", Role::OpenHat, 46 );
    role( "My Kit/Floor Tom.wav", Role::TomFloor, 41 );
    role( "My Kit/High Floor Tom.wav", Role::TomFloor, 43 );
    role( "My Kit/Tom Floor.wav", Role::TomFloor, 41 );       // the modifier, not the compound
    role( "My Kit/Tom 2 Floor Hi.wav", Role::TomFloor, 43 );
    role( "My Kit/Tom Low.wav", Role::TomLow, 45 );
    role( "My Kit/LT.wav", Role::TomLow, 45 );
    role( "My Kit/Mid Tom.wav", Role::TomMid, 47 );
    role( "My Kit/Tom Hi.wav", Role::TomHigh, 50 );
    role( "My Kit/Tom.wav", Role::Tom, 45 );
    role( "My Kit/Crash 1.wav", Role::Crash, 49 );
    role( "My Kit/Ride.wav", Role::Ride, 51 );
    role( "My Kit/Ride Bell.wav", Role::RideBell, 53 );
    role( "My Kit/Bell Ride Tip.wav", Role::RideBell, 53 );
    role( "My Kit/China.wav", Role::China, 52 );
    role( "My Kit/Splash.wav", Role::Splash, 55 );
    role( "My Kit/Tambourine.wav", Role::Tambourine, 54 );
    role( "My Kit/Cowbell.wav", Role::Cowbell, 56 );
    role( "My Kit/Cow Bell.wav", Role::Cowbell, 56 );
    role( "My Kit/Vibraslap.wav", Role::Vibraslap, 58 );
    role( "My Kit/Bongo Hi.wav", Role::Bongo, 60 );
    role( "My Kit/Bongo Low.wav", Role::Bongo, 61 );
    role( "My Kit/Conga.wav", Role::Conga, 63 );
    role( "My Kit/Conga Low.wav", Role::Conga, 64 );
    role( "My Kit/Timbale.wav", Role::Timbale, 65 );
    role( "My Kit/Timbale Lo.wav", Role::Timbale, 66 );
    role( "My Kit/Agogo.wav", Role::Agogo, 67 );
    role( "My Kit/Agogo Low.wav", Role::Agogo, 68 );
    role( "My Kit/Cabasa.wav", Role::Cabasa, 69 );
    role( "My Kit/Shaker.wav", Role::Shaker, 70 );
    role( "My Kit/Maracas.wav", Role::Shaker, 70 );
    role( "My Kit/Whistle.wav", Role::Whistle, 71 );
    role( "My Kit/Whistle Long.wav", Role::Whistle, 72 );
    role( "My Kit/Guiro.wav", Role::Guiro, 73 );
    role( "My Kit/Guiro Long.wav", Role::Guiro, 74 );
    role( "My Kit/Claves.wav", Role::Claves, 75 );
    role( "My Kit/Wood Block.wav", Role::Woodblock, 76 );
    role( "My Kit/Woodblock Low.wav", Role::Woodblock, 77 );
    role( "My Kit/Cuica.wav", Role::Cuica, 79 );
    role( "My Kit/Cuica Mute.wav", Role::Cuica, 78 );
    role( "My Kit/Triangle.wav", Role::Triangle, 81 );
    role( "My Kit/Triangle Mute.wav", Role::Triangle, 80 );

    std::printf( "=== roles from the folders above, nearest first ===\n" );
    role( "My Kit/Kicks/01.wav", Role::Kick, 36 );
    role( "My Kit/Snares/Tight.wav", Role::Snare, 38 );
    role( "Kicks/Snare Room/Bright.wav", Role::Snare, 38 );
    check( one( "My Kit/Kicks/01.wav" ).confidence < one( "My Kit/Kick 01.wav" ).confidence,
           "a folder's word counts for less than the file's own" );
    check( one( "My Kit/CH.wav" ).confidence < one( "My Kit/Closed Hat.wav" ).confidence,
           "an abbreviation counts for less than the word" );

    std::printf( "=== not drums ===\n" );
    check( one( "My Kit/Texture.wav" ).role == Role::None && !one( "My Kit/Texture.wav" ).ambiguous,
           "Texture is unclassified" );
    check( one( "My Kit/Bass Synth.wav" ).role == Role::None, "Bass Synth is not a kick" );

    // ============================================================ ambiguity
    std::printf( "=== ambiguity: reported, never guessed ===\n" );
    ambiguous( "My Kit/Kick Snare Layer.wav", {}, "kick/snare" );
    ambiguous( "My Kit/Open Closed Hat.wav", {}, "open-hat/closed-hat" );
    ambiguous( "My Kit/Bell.wav", {}, "ride-bell/cowbell" );
    ambiguous( "My Kit/Cymbal 2.wav", {}, "crash/ride" );
    ambiguous( "My Kit/Tom Low High.wav", {}, "low-tom/high-tom" );
    ambiguous( "My Kit/Crash Ride.wav", {}, "crash/ride" );
    // The abbreviation rule: "ch" is a hat only where it cannot be a chord.
    ambiguous( "My Kit/CH 01.wav", { "My Kit/CH 01.wav", "My Kit/Chord Stab.wav" }, "closed-hat/chord" );
    ambiguous( "My Kit/OH.wav", { "My Kit/OH.wav", "My Kit/Ohm Drone.wav" }, "open-hat/ohm" );
    check( one( "My Kit/CH 01.wav", { "My Kit/CH 01.wav", "My Kit/Crash.wav" } ).role == Role::ClosedHat,
           "CH beside drum words only is a closed hat" );
    check( one( "My Kit/CHH 01.wav", { "My Kit/CHH 01.wav", "My Kit/Chord Stab.wav" } ).role == Role::ClosedHat,
           "CHH is not CH: a chord beside it changes nothing" );
    check( one( "My Kit/Closed Hat.wav", { "My Kit/Closed Hat.wav", "My Kit/Chord Stab.wav" } ).role ==
               Role::ClosedHat,
           "a full word is not an abbreviation: a chord beside it changes nothing" );
    {
        const Plan p = planOf( { "My Kit/CH 01.wav", "My Kit/Chord Stab.wav" } );
        const PlanZone *z = zoneOn( p, 82 );
        check( p.ambiguous == 1 && p.unclassified == 1 && !zoneOn( p, 42 ),
               "an ambiguous CH is not put on the closed hat's key" );
        check( z && z->ambiguous && z->role == Role::None && z->layers.size() == 1 &&
                   z->layers[0].relPath == QLatin1String( "My Kit/CH 01.wav" ),
               "...but on a free key, first by path, marked ambiguous" );
        check( p.report.contains( "key=82|role=-|file=My Kit/CH 01.wav|layer=1/1|vel=1-127|rr=0|choke=0|"
                                  "by=ch (the folder also has \"chord\")|ambiguous=closed-hat/chord" ),
               "the report line says why and what it could be" );
    }

    // ============================================================= variants
    std::printf( "=== variants: velocity layers ===\n" );
    {
        const Plan p = planOf( { "My Kit/Snare_v3.wav", "My Kit/Snare_v1.wav", "My Kit/Snare_v2.wav" } );
        const PlanZone *z = zoneOn( p, 38 );
        check( p.zones.size() == 1 && layersText( z ) ==
                   "My Kit/Snare_v1.wav 1-41 rr0; My Kit/Snare_v2.wav 42-84 rr0; My Kit/Snare_v3.wav 85-127 rr0",
               "v1..v3 are three velocity layers of one zone, softest lowest: " + layersText( z ) );
    }
    {
        const Plan p = planOf( { "My Kit/Kick Hard.wav", "My Kit/Kick Soft.wav" } );
        const PlanZone *z = zoneOn( p, 36 );
        check( layersText( z ) == "My Kit/Kick Soft.wav 1-63 rr0; My Kit/Kick Hard.wav 64-127 rr0",
               "soft / hard split the range: " + layersText( z ) );
    }
    {
        const Plan p = planOf( { "My Kit/Snare v1 01.wav", "My Kit/Snare v1 02.wav", "My Kit/Snare v2 01.wav",
                                 "My Kit/Snare v2 02.wav" } );
        const PlanZone *z = zoneOn( p, 38 );
        check( layersText( z ) ==
                   "My Kit/Snare v1 01.wav 1-63 rr1; My Kit/Snare v1 02.wav 1-63 rr1; "
                   "My Kit/Snare v2 01.wav 64-127 rr2; My Kit/Snare v2 02.wav 64-127 rr2",
               "a velocity tag shared by two files is a round robin inside its window: " + layersText( z ) );
    }
    std::printf( "=== variants: round robin ===\n" );
    {
        const Plan p = planOf( { "My Kit/Clap 02.wav", "My Kit/Clap 01.wav", "My Kit/Clap 03.wav" } );
        const PlanZone *z = zoneOn( p, 39 );
        check( p.zones.size() == 1 && layersText( z ) ==
                   "My Kit/Clap 01.wav 1-127 rr1; My Kit/Clap 02.wav 1-127 rr1; My Kit/Clap 03.wav 1-127 rr1",
               "plain numbering is one round-robin group, in number order: " + layersText( z ) );
    }
    {
        const Plan p = planOf( { "My Kit/Clap 2.wav", "My Kit/Clap 10.wav" } );
        check( layersText( zoneOn( p, 39 ) ) == "My Kit/Clap 2.wav 1-127 rr1; My Kit/Clap 10.wav 1-127 rr1",
               "numbers order by value, not by text" );
    }
    {
        const Plan p = planOf( { "My Kit/Clap.wav" } );
        check( layersText( zoneOn( p, 39 ) ) == "My Kit/Clap.wav 1-127 rr0", "one file is no round robin" );
    }
    std::printf( "=== variants: overflow ===\n" );
    {
        QStringList k;
        for( int i = 1; i <= 6; ++i ) k << QStringLiteral( "My Kit/Kick %1.wav" ).arg( i, 2, 10, QLatin1Char( '0' ) );
        const Plan p = planOf( k );
        const PlanZone *a = zoneOn( p, 36 ), *b = zoneOn( p, 35 );
        check( a && a->layers.size() == 4 && !a->overflow, "six kicks: four layers on 36" );
        check( b && b->layers.size() == 2 && b->overflow &&
                   b->layers[0].relPath == QLatin1String( "My Kit/Kick 05.wav" ),
               "...and the next two on 35, the family's next key, marked overflow" );
    }
    {
        QStringList k;
        for( int i = 1; i <= 9; ++i ) k << QStringLiteral( "My Kit/Kick %1.wav" ).arg( i );
        k << QStringLiteral( "My Kit/Alpha.wav" );
        const Plan p = planOf( k );
        const PlanZone *c = zoneOn( p, 82 ), *u = zoneOn( p, 83 );
        check( c && c->role == Role::Kick && c->overflow && c->layers.size() == 1,
               "nine kicks: the ninth goes on the first free key, 82, marked overflow" );
        check( u && u->unclassified, "...and an unclassified file comes after it, on 83" );
    }
    {
        const Plan p = planOf( { "My Kit/Kick Deep.wav", "My Kit/BD Punch.wav" } );
        check( zoneOn( p, 36 ) && zoneOn( p, 36 )->layers[0].relPath == QLatin1String( "My Kit/BD Punch.wav" ) &&
                   zoneOn( p, 35 ) && zoneOn( p, 35 )->overflow,
               "two DIFFERENT kicks: the first by path on 36, the second on 35" );
    }
    {
        const Plan p = planOf( { "My Kit/Closed Hat A.wav", "My Kit/Closed Hat B.wav", "My Kit/Open Hat.wav",
                                 "My Kit/Pedal Hat.wav", "My Kit/Kick.wav" } );
        check( zoneOn( p, 42 ) && zoneOn( p, 42 )->choke == 1, "a closed hat is choke group 1" );
        check( zoneOn( p, 44 ) && zoneOn( p, 44 )->choke == 1, "a pedal hat is choke group 1" );
        check( zoneOn( p, 46 ) && zoneOn( p, 46 )->choke == 1, "an open hat is choke group 1" );
        check( zoneOn( p, 82 ) && zoneOn( p, 82 )->role == Role::ClosedHat && zoneOn( p, 82 )->choke == 1,
               "a second closed hat on a free key keeps the choke group" );
        check( zoneOn( p, 36 ) && zoneOn( p, 36 )->choke == 0, "a kick chokes nothing" );
    }

    // ===================================================== free keys, order
    std::printf( "=== unclassified files: free keys above GM, by path ===\n" );
    {
        const Plan p = planOf( { "My Kit/Zeta.wav", "My Kit/Alpha.wav", "My Kit/mid/Beta.wav" } );
        check( zoneOn( p, 82 ) && zoneOn( p, 82 )->layers[0].relPath == QLatin1String( "My Kit/Alpha.wav" ) &&
                   zoneOn( p, 83 ) && zoneOn( p, 83 )->layers[0].relPath == QLatin1String( "My Kit/mid/Beta.wav" ) &&
                   zoneOn( p, 84 ) && zoneOn( p, 84 )->layers[0].relPath == QLatin1String( "My Kit/Zeta.wav" ),
               "82, 83, 84 in path order, whatever the input order" );
        check( p.unclassified == 3 && zoneOn( p, 82 )->unclassified, "counted and marked unclassified" );
    }
    {
        QStringList many;
        for( int i = 0; i < 82; ++i ) many << QStringLiteral( "My Kit/Thing %1 x.wav" ).arg( i, 3, 10, QLatin1Char( '0' ) );
        const Plan p = planOf( many );
        check( zoneOn( p, 127 ) && zoneOn( p, 34 ) && zoneOn( p, 0 ), "past 127 the free keys go on at 34 down to 0" );
        check( p.zones.size() == 81 && p.noKey == 1 &&
                   p.report.contains( "key=-|role=-|file=My Kit/Thing 081 x.wav|no-free-key" ),
               "the 82nd unclassified file finds no key and is reported" );
    }

    // ======================================================== one-shots only
    std::printf( "=== not a one-shot ===\n" );
    {
        QVector<Input> in = { { "My Kit/Kick.wav", 0.4 }, { "My Kit/Pad Long.wav", 12.0 },
                              { "My Kit/Groove Loop.wav", 1.0 }, { "My Kit/Loops/Beat 1.wav", 1.0 } };
        const Plan p = plan( in, Options{} );
        check( p.zones.size() == 1 && p.notOneShot == 3, "a long file and a loop are not mapped" );
        check( p.report.contains( "key=-|role=-|file=My Kit/Pad Long.wav|not-one-shot=12.0s" ) &&
                   p.report.contains( "key=-|role=-|file=My Kit/Groove Loop.wav|not-one-shot=loop" ) &&
                   p.report.contains( "key=-|role=-|file=My Kit/Loops/Beat 1.wav|not-one-shot=loop" ),
               "...and the report says why" );
        Options o;
        o.maxSeconds = 20.0;
        check( plan( in, o ).zones.size() == 2, "the threshold is an option" );
    }

    // =============================================================== report
    std::printf( "=== the report ===\n" );
    {
        const Plan p = plan( { { "My Kit/BD 01.wav", 0.3 }, { "My Kit/BD 02.wav", 0.3 },
                               { "My Kit/Texture.wav", 0.3 }, { "My Kit/Kick Snare.wav", 0.3 } },
                             Options{}, 2 );
        const QStringList want = {
            "summary|files=4|mapped=4|zones=3|unclassified=1|ambiguous=1|not-one-shot=0|no-free-key=0|skipped=2|by-audio=0|split-by-sound=0",
            "key=36|role=kick|file=My Kit/BD 01.wav|layer=1/2|vel=1-127|rr=1|choke=0|by=bd",
            "key=36|role=kick|file=My Kit/BD 02.wav|layer=2/2|vel=1-127|rr=1|choke=0|by=bd",
            "key=82|role=-|file=My Kit/Kick Snare.wav|layer=1/1|vel=1-127|rr=0|choke=0|by=kick+snare|ambiguous=kick/snare",
            "key=83|role=-|file=My Kit/Texture.wav|layer=1/1|vel=1-127|rr=0|choke=0|unclassified",
        };
        check( p.report == want, "the report, line for line:\n  " + p.report.join( "\n  " ) );
    }

    std::printf( "\n%s: %d failure(s)\n", gFailures ? "FAILED" : "PASSED", gFailures );
    return gFailures ? 1 : 0;
}
