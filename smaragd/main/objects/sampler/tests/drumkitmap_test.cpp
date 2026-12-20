// THE DRUM-KIT PLANNER TEST (QBX-351, stage 1): map-drum-folder's classifier
// and its variant, overflow and free-key rules (app/objects/sampler/
// sdrumkitmap.h), driven as the pure function they are.
//
// EVERY NAME BELOW IS INVENTED (the author's legal rule of 2026-12-03): generic
// drum words in made-up folders, never a name copied from a real pack, vendor
// or machine.
//
// QBX-381 (the author's decisions of 2026-12-06) changed the KEYS: a plain
// number is a different sound, kicks go down from 36, snares on 38 and 40,
// the toms packed on 41 43 45 47 48, and the leftovers placed in a second
// pass near their role's keys or on top. Its sections are marked. QBX-390
// gave that second pass a direction for a glued variant (higher upward, lower
// downward), so a series lands in ascending keys. QBX-391 put pass 1 in
// pitch order too: a role's other standard keys go only to a variant marked
// on that key's side, so snare, conga and bongo series ascend as well.
// QBX-392 reserved the tom keys 41 43 45 47 48 for the toms: no other sound
// takes one, even an empty one, so a few leftovers moved off them (marked).
//
// WHY A UNIT TEST BESIDE THE .qxa: the case (sampler_drum_map) maps ONE
// generated folder, and one folder cannot hold every GM role the vocabulary
// claims, every ambiguity rule and every overflow path at once. Each section
// below isolates one rule; the sabotage of each family's rule and each variant
// rule is recorded in the PR (QBX-351) with the check that caught it.

#include "app/objects/sampler/sdrumkitmap.h"

#include <QString>
#include <QStringList>
#include <algorithm>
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

// This test's main(): run as `smaragd --unit-test drumkitmap_test` (QBX-471),
// registered by smaragd_unit_test() in main/CMakeLists.txt.
int smaragdUnitTest_drumkitmap_test( int /*argc*/, char ** /*argv*/ )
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
    // A LONE tom of any word is the lowest tom of its kit: 41 (QBX-381, the
    // toms are packed; "=== toms ===" below orders several).
    role( "My Kit/Floor Tom.wav", Role::TomFloor, 41 );
    role( "My Kit/High Floor Tom.wav", Role::TomFloor, 41 );
    check( one( "My Kit/High Floor Tom.wav" ).second, "High Floor Tom is the floor tom's HIGH one" );
    role( "My Kit/Tom Floor.wav", Role::TomFloor, 41 );       // the modifier, not the compound
    role( "My Kit/Tom 2 Floor Hi.wav", Role::TomFloor, 41 );
    role( "My Kit/Tom Low.wav", Role::TomLow, 41 );
    role( "My Kit/LT.wav", Role::TomLow, 41 );
    role( "My Kit/Mid Tom.wav", Role::TomMid, 41 );
    role( "My Kit/Tom Hi.wav", Role::TomHigh, 41 );
    role( "My Kit/Tom.wav", Role::Tom, 41 );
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
        const Plan p = planOf( { "My Kit/Snare v1 rr1.wav", "My Kit/Snare v1 rr2.wav", "My Kit/Snare v2 rr1.wav",
                                 "My Kit/Snare v2 rr2.wav" } );
        const PlanZone *z = zoneOn( p, 38 );
        check( p.zones.size() == 1 && layersText( z ) ==
                   "My Kit/Snare v1 rr1.wav 1-63 rr1; My Kit/Snare v1 rr2.wav 1-63 rr1; "
                   "My Kit/Snare v2 rr1.wav 64-127 rr2; My Kit/Snare v2 rr2.wav 64-127 rr2",
               "a velocity tag shared by two files is a round robin inside its window: " + layersText( z ) );
    }
    {
        const Plan p = planOf( { "My Kit/Kick 1 soft.wav", "My Kit/Kick 1 hard.wav", "My Kit/Kick 2 soft.wav",
                                 "My Kit/Kick 2 hard.wav" } );
        check( p.zones.size() == 2 &&
                   layersText( zoneOn( p, 36 ) ) == "My Kit/Kick 1 soft.wav 1-63 rr0; My Kit/Kick 1 hard.wav 64-127 rr0" &&
                   layersText( zoneOn( p, 35 ) ) == "My Kit/Kick 2 soft.wav 1-63 rr0; My Kit/Kick 2 hard.wav 64-127 rr0",
               "velocity layers stay on one key; a plain number beside them is another sound (QBX-381)" );
    }
    std::printf( "=== variants: round robin ===\n" );
    {
        const Plan p = planOf( { "My Kit/Clap rr2.wav", "My Kit/Clap rr1.wav", "My Kit/Clap rr3.wav" } );
        const PlanZone *z = zoneOn( p, 39 );
        check( p.zones.size() == 1 && layersText( z ) ==
                   "My Kit/Clap rr1.wav 1-127 rr1; My Kit/Clap rr2.wav 1-127 rr1; My Kit/Clap rr3.wav 1-127 rr1",
               "an rr marker makes one round-robin group, in number order: " + layersText( z ) );
    }
    {
        const Plan p = planOf( { "My Kit/Clap alt 1.wav", "My Kit/Clap alt 2.wav" } );
        const Plan q = planOf( { "My Kit/Clap_var1.wav", "My Kit/Clap_var2.wav" } );
        check( p.zones.size() == 1 && zoneOn( p, 39 ) && zoneOn( p, 39 )->layers.size() == 2 &&
                   q.zones.size() == 1 && zoneOn( q, 39 ) && zoneOn( q, 39 )->layers.size() == 2,
               "alt and var are round-robin markers too: one key" );
    }
    {
        const Plan p = planOf( { "My Kit/Clap rr2.wav", "My Kit/Clap rr10.wav" } );
        check( layersText( zoneOn( p, 39 ) ) == "My Kit/Clap rr2.wav 1-127 rr1; My Kit/Clap rr10.wav 1-127 rr1",
               "rr numbers order by value, not by text" );
    }
    {
        const Plan p = planOf( { "My Kit/Clap.wav" } );
        check( layersText( zoneOn( p, 39 ) ) == "My Kit/Clap.wav 1-127 rr0", "one file is no round robin" );
    }
    std::printf( "=== variants: more than four layers ===\n" );
    {
        QStringList k;
        for( int i = 1; i <= 6; ++i ) k << QStringLiteral( "My Kit/Kick rr%1.wav" ).arg( i );
        const Plan p = planOf( k );
        const PlanZone *a = zoneOn( p, 36 ), *b = zoneOn( p, 35 );
        check( p.zones.size() == 2 && a && a->layers.size() == 4 && !a->overflow, "six round-robin kicks: four layers on 36" );
        check( b && b->layers.size() == 2 && b->overflow &&
                   b->layers[0].relPath == QLatin1String( "My Kit/Kick rr5.wav" ),
               "...and the next two on 35, the family's next key, marked overflow" );
    }

    // ================================================= QBX-381: the keys
    std::printf( "=== plain numbers are different sounds (QBX-381) ===\n" );
    {
        const Plan p = planOf( { "My Kit/Kick 3.wav", "My Kit/Kick 1.wav", "My Kit/Kick 4.wav", "My Kit/Kick 2.wav" } );
        check( p.zones.size() == 4, "four numbered kicks are four zones" );
        for( int i = 1; i <= 4; ++i ) {
            const PlanZone *z = zoneOn( p, 37 - i );
            check( z && z->layers.size() == 1 && z->role == Role::Kick &&
                       z->layers[0].relPath == QStringLiteral( "My Kit/Kick %1.wav" ).arg( i ) &&
                       z->overflow == ( i > 1 ) && z->layers[0].rrGroup == 0,
                   QStringLiteral( "Kick %1 on %2, alone%3: %4" )
                       .arg( i ).arg( 37 - i ).arg( i > 1 ? ", overflow" : "" ).arg( layersText( z ) ) );
        }
    }
    {
        const Plan p = planOf( { "My Kit/Kick 10.wav", "My Kit/Kick 2.wav" } );
        check( zoneOn( p, 36 ) && zoneOn( p, 36 )->layers[0].relPath == QLatin1String( "My Kit/Kick 2.wav" ) &&
                   zoneOn( p, 35 ) && zoneOn( p, 35 )->layers[0].relPath == QLatin1String( "My Kit/Kick 10.wav" ),
               "plain numbers order by value, not by text: Kick 2 on 36, Kick 10 on 35" );
    }
    {
        const Plan p = planOf( { "My Kit/Kicks/01.wav", "My Kit/Kicks/02.wav" } );
        check( p.zones.size() == 2 && zoneOn( p, 36 ) && zoneOn( p, 35 ),
               "numbered files in a role's folder are different sounds too" );
    }
    {
        const Plan p = planOf( { "My Kit/Hat 1.wav", "My Kit/Hat 2.wav", "My Kit/Kick.wav" } );
        check( zoneOn( p, 42 ) && zoneOn( p, 42 )->layers.size() == 1 && zoneOn( p, 40 ) &&
                   zoneOn( p, 40 )->role == Role::ClosedHat && zoneOn( p, 40 )->overflow &&
                   zoneOn( p, 40 )->choke == 1 && !zoneOn( p, 41 ) && !zoneOn( p, 43 ),
               "Hat 2 is a second closed hat, near 42 but off the tom keys (40, QBX-392), choke group 1, overflow" );
    }

    std::printf( "=== kicks: 36, then downward (QBX-381) ===\n" );
    {
        QStringList k;
        for( int i = 1; i <= 10; ++i ) k << QStringLiteral( "My Kit/Kick %1.wav" ).arg( i );
        k << QStringLiteral( "My Kit/Alpha.wav" );
        const Plan p = planOf( k );
        bool down = true;
        for( int i = 1; i <= 7; ++i ) {
            const PlanZone *z = zoneOn( p, 37 - i );
            down = down && z && z->layers[0].relPath == QStringLiteral( "My Kit/Kick %1.wav" ).arg( i );
        }
        check( down, "kicks 1..7 on 36, 35, ..., 30: downward, at most six keys below 36" );
        check( !zoneOn( p, 37 ) && !zoneOn( p, 29 ), "never above 36, never more than six below" );
        check( zoneOn( p, 82 ) && zoneOn( p, 82 )->role == Role::Kick && zoneOn( p, 82 )->overflow &&
                   zoneOn( p, 82 )->layers[0].relPath == QLatin1String( "My Kit/Kick 8.wav" ) &&
                   zoneOn( p, 84 ) && zoneOn( p, 84 )->layers[0].relPath == QLatin1String( "My Kit/Kick 10.wav" ),
               "nothing free nearby: kicks 8..10 go on top, 82..84, overflow" );
        check( zoneOn( p, 85 ) && zoneOn( p, 85 )->unclassified,
               "...and an unclassified file after every leftover, on 85" );
    }

    std::printf( "=== snares: 38 and 40, then near them (QBX-381) ===\n" );
    {
        const Plan p = planOf( { "My Kit/Snare 1.wav", "My Kit/Snare 2.wav", "My Kit/Snare 3.wav", "My Kit/Snare 4.wav" } );
        check( zoneOn( p, 38 ) && zoneOn( p, 38 )->layers[0].relPath == QLatin1String( "My Kit/Snare 1.wav" ) &&
                   !zoneOn( p, 38 )->overflow &&
                   zoneOn( p, 40 ) && zoneOn( p, 40 )->layers[0].relPath == QLatin1String( "My Kit/Snare 2.wav" ) &&
                   zoneOn( p, 40 )->overflow,
               "Snare 1 on 38, Snare 2 on 40 (overflow: not the first key)" );
        check( zoneOn( p, 37 ) && zoneOn( p, 37 )->layers[0].relPath == QLatin1String( "My Kit/Snare 3.wav" ) &&
                   zoneOn( p, 39 ) && zoneOn( p, 39 )->layers[0].relPath == QLatin1String( "My Kit/Snare 4.wav" ),
               "Snare 3 and 4 on the nearest free keys, the lower first: 37, 39" );
    }
    {
        // TWO PASSES: the side stick and the clap get their own keys BEFORE
        // the leftovers look for one; a third and fourth snare go round them.
        const Plan p = planOf( { "My Kit/Snare 1.wav", "My Kit/Snare 2.wav", "My Kit/Snare 3.wav",
                                 "My Kit/Snare 4.wav", "My Kit/Rim.wav", "My Kit/Clap.wav" } );
        check( zoneOn( p, 37 ) && zoneOn( p, 37 )->role == Role::SideStick && zoneOn( p, 39 ) &&
                   zoneOn( p, 39 )->role == Role::Clap,
               "a leftover snare never takes the side stick's or the clap's key" );
        check( zoneOn( p, 36 ) && zoneOn( p, 36 )->layers[0].relPath == QLatin1String( "My Kit/Snare 3.wav" ) &&
                   zoneOn( p, 42 ) && zoneOn( p, 42 )->layers[0].relPath == QLatin1String( "My Kit/Snare 4.wav" ) &&
                   !zoneOn( p, 41 ),
               "...Snare 3 on 36, Snare 4 on 42 (two from 38 and 40; 41, one from 40, is a tom key: QBX-392)" );
    }
    {
        const Plan p = planOf( { "My Kit/Bongo Hi 1.wav", "My Kit/Bongo Hi 2.wav", "My Kit/Bongo Low.wav" } );
        check( zoneOn( p, 60 ) && zoneOn( p, 60 )->layers[0].relPath == QLatin1String( "My Kit/Bongo Hi 1.wav" ) &&
                   zoneOn( p, 61 ) && zoneOn( p, 61 )->layers[0].relPath == QLatin1String( "My Kit/Bongo Low.wav" ) &&
                   !zoneOn( p, 61 )->overflow,
               "pass 1 gives the low bongo its own key before a second high bongo may take it" );
        check( zoneOn( p, 59 ) && zoneOn( p, 59 )->layers[0].relPath == QLatin1String( "My Kit/Bongo Hi 2.wav" ) &&
                   zoneOn( p, 59 )->overflow,
               "...the second high bongo goes near, on 59" );
    }

    std::printf( "=== toms: packed on 41 43 45 47 48 (QBX-381) ===\n" );
    auto tomsOn = []( const Plan &p, const QList<int> &keys, const QStringList &files ) {
        bool ok = p.zones.size() == keys.size();
        for( int i = 0; i < keys.size(); ++i ) {
            const PlanZone *z = zoneOn( p, keys[i] );
            ok = ok && z && z->layers[0].relPath == files[i] && !z->overflow;
        }
        return ok;
    };
    {
        const Plan p = planOf( { "My Kit/Tom 1.wav", "My Kit/Tom 2.wav", "My Kit/Tom 3.wav", "My Kit/Tom 4.wav",
                                 "My Kit/Tom 5.wav" } );
        check( tomsOn( p, { 48, 47, 45, 43, 41 },
                       { "My Kit/Tom 1.wav", "My Kit/Tom 2.wav", "My Kit/Tom 3.wav", "My Kit/Tom 4.wav",
                         "My Kit/Tom 5.wav" } ),
               "Tom 1..5 on 48, 47, 45, 43, 41: Tom 1 is the highest" );
    }
    {
        const Plan p = planOf( { "My Kit/Tom 1.wav", "My Kit/Tom 2.wav", "My Kit/Tom 3.wav" } );
        check( tomsOn( p, { 45, 43, 41 }, { "My Kit/Tom 1.wav", "My Kit/Tom 2.wav", "My Kit/Tom 3.wav" } ),
               "Tom 1..3 packed from 41: 45, 43, 41" );
    }
    {
        const Plan p = planOf( { "My Kit/High Tom.wav", "My Kit/Mid Tom.wav", "My Kit/Low Tom.wav", "My Kit/Floor Tom.wav" } );
        check( tomsOn( p, { 41, 43, 45, 47 },
                       { "My Kit/Floor Tom.wav", "My Kit/Low Tom.wav", "My Kit/Mid Tom.wav", "My Kit/High Tom.wav" } ),
               "floor, low, mid, high on 41, 43, 45, 47" );
    }
    {
        const Plan p = planOf( { "My Kit/High Tom.wav", "My Kit/Mid Tom.wav", "My Kit/Low Tom.wav",
                                 "My Kit/Floor Tom.wav", "My Kit/Tom.wav" } );
        check( tomsOn( p, { 41, 43, 45, 47, 48 },
                       { "My Kit/Floor Tom.wav", "My Kit/Low Tom.wav", "My Kit/Tom.wav", "My Kit/Mid Tom.wav",
                         "My Kit/High Tom.wav" } ),
               "with a plain tom: floor < low < tom < mid < high, the high one on 48" );
    }
    {
        const Plan p = planOf( { "My Kit/High Floor Tom.wav", "My Kit/Floor Tom.wav", "My Kit/Low Tom.wav" } );
        check( tomsOn( p, { 41, 43, 45 },
                       { "My Kit/Floor Tom.wav", "My Kit/High Floor Tom.wav", "My Kit/Low Tom.wav" } ),
               "the high floor tom between the floor tom and the low one" );
    }
    {
        QStringList t;
        for( int i = 1; i <= 6; ++i ) t << QStringLiteral( "My Kit/Tom %1.wav" ).arg( i );
        const Plan p = planOf( t );
        check( tomsOn( Plan{ p.zones.mid( 0, 5 ) }, { 41, 43, 45, 47, 48 },
                       { "My Kit/Tom 6.wav", "My Kit/Tom 5.wav", "My Kit/Tom 4.wav", "My Kit/Tom 3.wav",
                         "My Kit/Tom 2.wav" } ),
               "six toms: Tom 6..2 packed on 41..48" );
        check( zoneOn( p, 49 ) && zoneOn( p, 49 )->layers[0].relPath == QLatin1String( "My Kit/Tom 1.wav" ) &&
                   zoneOn( p, 49 )->overflow,
               "...the sixth, Tom 1, a leftover, upward from 48: 49, overflow" );
        t << QStringLiteral( "My Kit/Crash.wav" );
        const Plan q = planOf( t );
        check( zoneOn( q, 49 ) && zoneOn( q, 49 )->role == Role::Crash && zoneOn( q, 50 ) &&
                   zoneOn( q, 50 )->layers[0].relPath == QLatin1String( "My Kit/Tom 1.wav" ),
               "...on 50 when the crash has 49" );
    }
    {
        // Toms placed by their SOUND: packed by measured pitch, lowest on 41.
        QVector<Input> in;
        const double pitch[] = { 180.0, 90.0, 130.0 };
        const char *names[] = { "My Kit/Sample A.wav", "My Kit/Sample B.wav", "My Kit/Sample C.wav" };
        for( int i = 0; i < 3; ++i ) {
            Input x{ QString::fromUtf8( names[i] ), 0.4 };
            x.analysed = true;
            x.audio    = Role::Tom;
            x.pitch    = pitch[i];
            in << x;
        }
        in << Input{ "My Kit/Floor Tom.wav", 0.4 };
        const Plan p = plan( in, Options{} );
        check( p.byAudio == 3 &&
                   tomsOn( p, { 41, 43, 45, 47 },
                           { "My Kit/Floor Tom.wav", "My Kit/Sample B.wav", "My Kit/Sample C.wav",
                             "My Kit/Sample A.wav" } ),
               "toms by sound sort by pitch (90, 130, 180 Hz) onto the packed keys, after the named floor tom" );
        check( zoneOn( p, 43 ) && zoneOn( p, 43 )->role == Role::Tom && zoneOn( p, 43 )->byAudio,
               "...keeping the role tom, marked by-audio" );
    }

    // ============================================ QBX-389: glued words
    std::printf( "=== glued variant suffixes are read (QBX-389) ===\n" );
    auto variantOf = []( const char *path, Role want, int variant, bool second = false ) {
        const QString p = QString::fromUtf8( path );
        const Classification c = one( p );
        check( c.role == want && !c.ambiguous && c.variant == variant && c.second == second,
               QStringLiteral( "%1 is %2, variant %3%4 (got %5, variant %6, second %7, by %8)" )
                   .arg( p, roleName( want ) ).arg( variant ).arg( second ? ", the low one" : "" )
                   .arg( roleName( c.role ) ).arg( c.variant ).arg( c.second ).arg( c.by ) );
    };
    variantOf( "My Kit/Kickl.wav", Role::Kick, -1 );
    variantOf( "My Kit/Rimh.wav", Role::SideStick, 1 );
    variantOf( "My Kit/Claphhh.wav", Role::Clap, 3 );
    variantOf( "Perc/Bongoh.wav", Role::Bongo, 1 );
    variantOf( "Perc/Bongolll.wav", Role::Bongo, -3 );            // a lower bongo is NOT the low one (QBX-391)
    variantOf( "Perc/Bongo Hi l.wav", Role::Bongo, 0 );           // "l" alone is no glued suffix
    variantOf( "Perc/Bongo High.wav", Role::Bongo, 0 );
    variantOf( "Perc/Timbalehh.wav", Role::Timbale, 2 );
    variantOf( "Toms/Rack Tomll.wav", Role::Tom, -2 );
    variantOf( "Toms/Floor Tomh.wav", Role::TomFloor, 1 );        // a compound's word carries it
    variantOf( "My Kit/BassDrumh.wav", Role::Kick, 1 );
    variantOf( "My Kit/SideStickl.wav", Role::SideStick, -1 );
    variantOf( "My Kit/Drml.wav", Role::None, 0 );                // not a stem: nothing
    variantOf( "My Kit/Snrl.wav", Role::Snare, -1 );              // an abbreviation is a stem
    // Hats and cymbals: s short, l long; an s after a full word is a plural.
    variantOf( "Hats/Ohhl.wav", Role::OpenHat, 1 );
    variantOf( "Hats/Phhs.wav", Role::PedalHat, -1 );
    variantOf( "Cymbals/Crashl.wav", Role::Crash, 1 );
    variantOf( "Cymbals/Rides.wav", Role::Ride, 0 );
    variantOf( "My Kit/Hats/Bright.wav", Role::ClosedHat, 0 );
    check( one( "My Kit/Crashh.wav" ).role == Role::None, "h is no variant of a cymbal: Crashh says nothing" );
    check( one( "My Kit/Kicks.wav" ).role == Role::Kick && one( "My Kit/Kicks.wav" ).variant == 0,
           "s is no variant of a kick: Kicks is a plural" );

    std::printf( "=== ordinary words are not split (QBX-389) ===\n" );
    for( const char *w : { "Hall", "Shell", "Dull", "Chill", "Spill", "Toll", "Doll", "Tomb", "Hatch",
                           "Kickzo", "Snareme", "Hhl" } ) {
        const QString p = QStringLiteral( "My Kit/%1.wav" ).arg( QString::fromUtf8( w ) );
        const Classification c = one( p );
        check( c.role == Role::None && !c.ambiguous && c.variant == 0,
               QStringLiteral( "%1 says nothing (got %2, variant %3)" ).arg( p, roleName( c.role ) ).arg( c.variant ) );
    }

    std::printf( "=== short forms and abbreviations (QBX-389) ===\n" );
    role( "My Kit/Cowbe.wav", Role::Cowbell, 56 );
    role( "My Kit/Shak 2.wav", Role::Shaker, 70 );
    role( "My Kit/Caba.wav", Role::Cabasa, 69 );
    role( "My Kit/Tria.wav", Role::Triangle, 81 );
    role( "My Kit/Snar.wav", Role::Snare, 38 );                   // two snare words, one role
    role( "My Kit/Hiha.wav", Role::ClosedHat, 42 );
    role( "My Kit/SST 02.wav", Role::SideStick, 37 );
    role( "My Kit/Sstk.wav", Role::SideStick, 37 );
    check( one( "My Kit/Clos.wav" ).role == Role::None, "Clos is no short form: closed hat and the modifier closed" );
    check( one( "My Kit/Cow.wav" ).role == Role::None, "three letters are no short form" );
    check( one( "My Kit/Shak.wav" ).confidence < one( "My Kit/Shaker.wav" ).confidence,
           "a short form counts as an abbreviation" );
    ambiguous( "My Kit/Shak.wav", { "My Kit/Shak.wav", "My Kit/Shakuhachi.wav" }, "shaker/shakuhachi" );

    std::printf( "=== an abbreviation never collides with its own variants (QBX-389) ===\n" );
    {
        const QStringList f = { "Hats/Ohh.wav", "Hats/Ohhl.wav", "Hats/Ohhs.wav" };
        check( one( "Hats/Ohh.wav", f ).role == Role::OpenHat && !one( "Hats/Ohh.wav", f ).ambiguous,
               "Ohh beside Ohhl and Ohhs is an open hat" );
        check( one( "My Kit/Sstk.wav", { "My Kit/Sstk.wav", "My Kit/Sstkl.wav" } ).role == Role::SideStick,
               "Sstk beside Sstkl is a side stick" );
        check( one( "My Kit/Ch.wav", { "My Kit/Ch.wav", "My Kit/Chl.wav" } ).role == Role::ClosedHat,
               "Ch beside Chl (its own variant letters) is a closed hat" );
        check( one( "My Kit/Oh.wav", { "My Kit/Oh.wav", "My Kit/Ohhl.wav" } ).role == Role::OpenHat,
               "Oh beside Ohhl (a longer abbreviation's variant: drum vocabulary) is an open hat" );
        check( one( "My Kit/Ch.wav", { "My Kit/Ch.wav", "My Kit/Chin Up.wav" } ).role == Role::ClosedHat,
               "Ch beside Chin (a short form of china: drum vocabulary) is a closed hat" );
        check( one( "My Kit/CP.wav", { "My Kit/CP.wav", "My Kit/Cpxl.wav" } ).ambiguous,
               "...but CP beside Cpxl is still ambiguous" );
    }

    std::printf( "=== variants: the plain one first, then nearest (QBX-389) ===\n" );
    {
        const Plan p = planOf( { "My Kit/Snareh.wav", "My Kit/Snare.wav", "My Kit/Snarel.wav" } );
        check( p.zones.size() == 3, "three snare variants are three sounds" );
        check( zoneOn( p, 38 ) && zoneOn( p, 38 )->layers[0].relPath == QLatin1String( "My Kit/Snare.wav" ) &&
                   !zoneOn( p, 38 )->overflow,
               "the plain snare is the primary, on 38" );
        check( zoneOn( p, 40 ) && zoneOn( p, 40 )->layers[0].relPath == QLatin1String( "My Kit/Snareh.wav" ) &&
                   zoneOn( p, 37 ) && zoneOn( p, 37 )->layers[0].relPath == QLatin1String( "My Kit/Snarel.wav" ),
               "...the higher one on the snare's other key 40, above it, the lower one near and below, 37 (QBX-391)" );
        check( p.report.contains( "key=37|role=snare|file=My Kit/Snarel.wav|layer=1/1|vel=1-127|rr=0|choke=0|"
                                  "by=snarel|overflow" ),
               "the report names the glued word: " + p.report.join( " / " ) );
    }
    {
        const Plan p = planOf( { "Toms/Rack Tomhh.wav", "Toms/Rack Tom.wav", "Toms/Rack Toml.wav", "Toms/Rack Tomh.wav",
                                 "Toms/Rack Tomll.wav" } );
        check( tomsOn( p, { 41, 43, 45, 47, 48 },
                       { "Toms/Rack Tomll.wav", "Toms/Rack Toml.wav", "Toms/Rack Tom.wav", "Toms/Rack Tomh.wav", "Toms/Rack Tomhh.wav" } ),
               "Rack Tomll..Rack Tomhh packed lowest first on 41 43 45 47 48" );
    }
    {
        const Plan p = planOf( { "Perc/Bongoh.wav", "Perc/Bongo.wav", "Perc/Bongol.wav" } );
        check( zoneOn( p, 60 ) && zoneOn( p, 60 )->layers[0].relPath == QLatin1String( "Perc/Bongo.wav" ) &&
                   zoneOn( p, 61 ) && zoneOn( p, 61 )->layers[0].relPath == QLatin1String( "Perc/Bongoh.wav" ) &&
                   zoneOn( p, 61 )->overflow,
               "the plain bongo on the high key 60, the higher one on the pair's other key 61, above it (QBX-391)" );
        check( zoneOn( p, 59 ) && zoneOn( p, 59 )->layers[0].relPath == QLatin1String( "Perc/Bongol.wav" ) &&
                   zoneOn( p, 59 )->overflow,
               "...the lower one near and downward, on 59 (QBX-391)" );
    }
    {
        const Plan p = planOf( { "Hats/Ohhl.wav", "Hats/Ohh.wav", "Hats/Ohhs.wav", "Kick.wav" } );
        check( zoneOn( p, 46 ) && zoneOn( p, 46 )->layers[0].relPath == QLatin1String( "Hats/Ohh.wav" ) &&
                   zoneOn( p, 44 ) && zoneOn( p, 44 )->layers[0].relPath == QLatin1String( "Hats/Ohhs.wav" ) &&
                   zoneOn( p, 49 ) && zoneOn( p, 49 )->layers[0].relPath == QLatin1String( "Hats/Ohhl.wav" ) &&
                   zoneOn( p, 44 )->choke == 1 && zoneOn( p, 49 )->choke == 1 && p.ambiguous == 0,
               "the plain open hat on 46, the short one on 44, the long one on 49 (past the tom keys 45 and "
               "47 48, QBX-392), all choke 1" );
    }

    // ===================================== QBX-390: pass 2 has a direction
    std::printf( "=== variants go their own way in pass 2 (QBX-390) ===\n" );
    // A leftover marked above the plain sound looks upward first, one marked
    // below downward first, so a series lands in ascending keys. The shaker
    // has ONE standard key (70), so every variant of it is a pass-2 leftover.
    const QStringList series = { "Perc/Shakerlll.wav", "Perc/Shakerll.wav", "Perc/Shakerl.wav",
                                 "Perc/Shaker.wav",    "Perc/Shakerh.wav",  "Perc/Shakerhh.wav" };
    auto keyOf = []( const Plan &p, const QString &file ) {
        for( const PlanZone &z : p.zones )
            for( const PlanLayer &l : z.layers )
                if( l.relPath == file ) return z.key;
        return -1;
    };
    auto ascending = [&]( const Plan &p, const QList<int> &want, const QString &what ) {
        QList<int> got;
        bool up = true;
        for( int i = 0; i < series.size(); ++i ) {
            got << keyOf( p, series[i] );
            if( i > 0 ) up = up && got[i] > got[i - 1];
        }
        QStringList g;
        for( int k : got ) g << QString::number( k );
        check( up && !got.contains( -1 ),
               what + QStringLiteral( ": lll < ll < l < plain < h < hh in keys (got %1)" ).arg( g.join( ' ' ) ) );
        check( got == want, what + QStringLiteral( ": the keys are %1" ).arg( g.join( ' ' ) ) );
    };
    {
        QStringList in = series;
        std::reverse( in.begin(), in.end() );
        const Plan p = planOf( in );
        ascending( p, { 67, 68, 69, 70, 71, 72 }, "an empty kit" );
        check( zoneOn( p, 70 ) && !zoneOn( p, 70 )->overflow && zoneOn( p, 69 ) && zoneOn( p, 69 )->overflow &&
                   zoneOn( p, 71 ) && zoneOn( p, 71 )->overflow,
               "...the plain shaker on 70, the variants off it marked overflow" );
    }
    {
        // The plain key's neighbours partly taken, and not alike on its two
        // sides: the cabasa on 69 (below), the guiro on 73 (above). A search
        // in both directions puts l on 71, above the plain one.
        QStringList in = series;
        in << "Perc/Cabasa.wav" << "Perc/Guiro.wav";
        const Plan p = planOf( in );
        check( zoneOn( p, 69 ) && zoneOn( p, 69 )->role == Role::Cabasa && zoneOn( p, 73 ) &&
                   zoneOn( p, 73 )->role == Role::Guiro,
               "the cabasa keeps 69 and the guiro 73" );
        ascending( p, { 66, 67, 68, 70, 71, 72 }, "a partly filled kit" );
    }
    {
        // Its own way full within kNearby: the other way, then the top.
        QStringList in = { "Perc/Shaker.wav", "Perc/Shakerh.wav", "Perc/Whistle.wav", "Perc/Whistle Long.wav",
                           "Perc/Guiro.wav", "Perc/Guiro Long.wav", "Perc/Claves.wav", "Perc/Woodblock.wav" };
        const Plan p = planOf( in );
        check( keyOf( p, "Perc/Shakerh.wav" ) == 69,
               QStringLiteral( "71..76 taken: the higher shaker goes the other way, 69 (got %1)" )
                   .arg( keyOf( p, "Perc/Shakerh.wav" ) ) );
        in << "Perc/Cabasa.wav" << "Perc/Agogo.wav" << "Perc/Agogo Low.wav" << "Perc/Timbale.wav"
           << "Perc/Timbale Low.wav" << "Perc/Conga.wav" << "Perc/Conga Low.wav";
        const Plan q = planOf( in );
        check( keyOf( q, "Perc/Shakerh.wav" ) == 82 && zoneOn( q, 82 ) && zoneOn( q, 82 )->overflow,
               QStringLiteral( "64..76 taken: on top, 82 (got %1)" ).arg( keyOf( q, "Perc/Shakerh.wav" ) ) );
    }
    {
        // A plain NUMBER is no mark: numbered sounds keep the nearest key
        // either way (Snare 3 on 37, Snare 4 on 39 above), numbered kicks
        // keep going down. A kick marked higher goes up.
        const Plan p = planOf( { "My Kit/Kick.wav", "My Kit/Kickl.wav", "My Kit/Kickh.wav", "My Kit/Kickll.wav" } );
        check( keyOf( p, "My Kit/Kickll.wav" ) == 34 && keyOf( p, "My Kit/Kickl.wav" ) == 35 &&
                   keyOf( p, "My Kit/Kick.wav" ) == 36 && keyOf( p, "My Kit/Kickh.wav" ) == 37,
               QStringLiteral( "kicks ll, l, plain, h on 34 35 36 37 (got %1 %2 %3 %4)" )
                   .arg( keyOf( p, "My Kit/Kickll.wav" ) ).arg( keyOf( p, "My Kit/Kickl.wav" ) )
                   .arg( keyOf( p, "My Kit/Kick.wav" ) ).arg( keyOf( p, "My Kit/Kickh.wav" ) ) );
    }

    // ============================== QBX-391: pass 1 is in pitch order too
    std::printf( "=== a role's other standard keys go only to a variant on that side (QBX-391) ===\n" );
    // The author's decision of 2026-12-07 ("only in pitch order"): a role's
    // further standard key goes in pass 1 only to a variant marked on that
    // key's side of the role's first key (the plain sound's), nearest to the
    // plain one first; a key above to h, hh, ..., below to l, ll, .... The
    // other key of a low/high pair is such a further key (bongo 61, conga 64
    // and 62), so a lower variant is no longer the pair's low instrument. In
    // pass 2 a variant searches outward from the series' nearest variant on
    // its side, so hh lands above h. Every series below must land in
    // STRICTLY ascending keys, lll < ll < l < plain < h < hh.
    auto inOrder = [&]( const QStringList &ser, const QStringList &extra, const QList<int> &want,
                        const QString &what ) {
        QStringList in = ser;
        std::reverse( in.begin(), in.end() );
        in << extra;
        const Plan p = planOf( in );
        QList<int> got;
        bool up = true;
        for( int i = 0; i < ser.size(); ++i ) {
            got << keyOf( p, ser[i] );
            if( i > 0 ) up = up && got[i] > got[i - 1];
        }
        QStringList g;
        for( int k : got ) g << QString::number( k );
        check( up && !got.contains( -1 ), what + QStringLiteral( ": ascending with the marks (got %1)" ).arg( g.join( ' ' ) ) );
        check( got == want, what + QStringLiteral( ": the keys are %1" ).arg( g.join( ' ' ) ) );
        for( const QString &e : extra )
            check( keyOf( p, e ) >= 0, what + QStringLiteral( ": %1 still mapped" ).arg( e ) );
        return p;
    };
    auto seriesOf = []( const char *dir, const char *word ) {
        QStringList s;
        for( const char *m : { "lll", "ll", "l", "", "h", "hh" } )
            s << QStringLiteral( "%1/%2%3.wav" ).arg( QString::fromUtf8( dir ), QString::fromUtf8( word ),
                                                       QString::fromUtf8( m ) );
        return s;
    };
    const QStringList snares = seriesOf( "My Kit", "Snare" );
    const QStringList congas = seriesOf( "Perc", "Conga" );
    const QStringList bongos = seriesOf( "Perc", "Bongo" );
    {
        // hh: 41, above h's 40, is a tom key, so 42 (QBX-392).
        const Plan p = inOrder( snares, {}, { 35, 36, 37, 38, 40, 42 }, "a snare series, an empty kit" );
        check( zoneOn( p, 40 ) && zoneOn( p, 40 )->layers[0].relPath == QLatin1String( "My Kit/Snareh.wav" ),
               "...the snare's other key, 40, goes to the higher one, never to Snarel" );
        check( !zoneOn( p, 39 ), "...and hh does not drop into 39, below h" );
    }
    // The side stick on 37 and the clap on 39, around the plain snare.
    inOrder( snares, { "My Kit/Rim.wav", "My Kit/Clap.wav" }, { 34, 35, 36, 38, 40, 42 },
             "a snare series, a partly filled kit" );
    {
        const Plan p = inOrder( congas, {}, { 60, 61, 62, 63, 64, 65 }, "a conga series, an empty kit" );
        check( zoneOn( p, 64 ) && zoneOn( p, 64 )->layers[0].relPath == QLatin1String( "Perc/Congah.wav" ) &&
                   zoneOn( p, 62 ) && zoneOn( p, 62 )->layers[0].relPath == QLatin1String( "Perc/Congal.wav" ),
               "...the low conga's 64 to the higher one, the mute's 62 to the lower one" );
    }
    // A bongo on 60 and a timbale on 65, either side of the series.
    inOrder( congas, { "Perc/Bongo.wav", "Perc/Timbale.wav" }, { 59, 61, 62, 63, 64, 66 },
             "a conga series, a partly filled kit" );
    {
        const Plan p = inOrder( bongos, {}, { 57, 58, 59, 60, 61, 62 }, "a bongo series, an empty kit" );
        check( zoneOn( p, 61 ) && zoneOn( p, 61 )->layers[0].relPath == QLatin1String( "Perc/Bongoh.wav" ),
               "...the low bongo's 61 to the higher one" );
    }
    // The vibraslap on 58 below, a conga on 63 above.
    inOrder( bongos, { "Perc/Vibraslap.wav", "Perc/Conga.wav" }, { 56, 57, 59, 60, 61, 62 },
             "a bongo series, a partly filled kit" );
    {
        // A NAMED low bongo is still the pair's low one and keeps 61 (on main
        // before QBX-391, Bongol took it from him).
        const Plan p = inOrder( bongos, { "Perc/Bongo Low.wav" }, { 57, 58, 59, 60, 62, 63 },
                                "a bongo series beside a named low bongo" );
        check( zoneOn( p, 61 ) && zoneOn( p, 61 )->layers[0].relPath == QLatin1String( "Perc/Bongo Low.wav" ) &&
                   !zoneOn( p, 61 )->overflow,
               "...the named low bongo on 61, its own first key" );
    }
    {
        // No plain sound: the role's first key is still the reference, held
        // by the variant nearest to plain (Snarel).
        inOrder( { "My Kit/Snarell.wav", "My Kit/Snarel.wav", "My Kit/Snareh.wav", "My Kit/Snarehh.wav" }, {},
                 { 37, 38, 40, 42 }, "a snare series without a plain one" );
        inOrder( { "My Kit/Snarell.wav", "My Kit/Snarel.wav" }, {}, { 37, 38 },
                 "two lower snares without a plain one" );
    }
    {
        // The kick's other key, 35, lies below 36: a higher kick never takes it.
        inOrder( { "My Kit/Kick.wav", "My Kit/Kickh.wav", "My Kit/Kickhh.wav" }, {}, { 36, 37, 38 },
                 "a kick with higher variants" );
    }
    {
        // A cymbal's marks are s (short, below) and l (long, above), the
        // parser's sign: the crash's other key, 57, goes to the long one.
        // (An s counts only after an abbreviation: "Crashs" is a plural.)
        // The short one steps over the tom keys 48 and 47 to 46 (QBX-392).
        inOrder( { "Cymbals/Crshs.wav", "Cymbals/Crsh.wav", "Cymbals/Crshl.wav" }, {}, { 46, 49, 57 },
                 "a crash with a short and a long variant" );
    }
    {
        // An unmarked second sound keeps today's rule: Snare 2 takes 40.
        const Plan p = planOf( { "My Kit/Snare.wav", "My Kit/Snare 2.wav", "My Kit/Snarel.wav" } );
        check( keyOf( p, "My Kit/Snare 2.wav" ) == 40 && keyOf( p, "My Kit/Snarel.wav" ) == 37,
               QStringLiteral( "a numbered snare still takes 40, the lower one goes below (got %1 %2)" )
                   .arg( keyOf( p, "My Kit/Snare 2.wav" ) ).arg( keyOf( p, "My Kit/Snarel.wav" ) ) );
    }

    // ==================================== QBX-392: the tom keys are the toms'
    std::printf( "=== the tom keys 41 43 45 47 48 are reserved for the toms (QBX-392) ===\n" );
    // The author's decision of 2026-12-07: no sound but a tom takes a tom
    // key, in either pass, even one the kit leaves empty. A leftover whose
    // search reaches one steps over it and goes on the same way (within
    // kNearby), then the other way, then the top. Hat and cymbal variants
    // keep "short below the plain sound, long above"; every series below
    // stays in ascending keys with its marks, whatever the number of toms.
    const QList<int> tomKeys = { 41, 43, 45, 47, 48 };
    auto isTomRole = []( Role r ) {
        return r == Role::TomFloor || r == Role::TomLow || r == Role::Tom || r == Role::TomMid ||
               r == Role::TomHigh;
    };
    auto offTomKeys = [&]( const Plan &p, const QString &what ) {
        QStringList bad;
        for( const PlanZone &z : p.zones )
            if( tomKeys.contains( z.key ) && !isTomRole( z.role ) )
                bad << QStringLiteral( "%1 on %2" ).arg( z.layers.value( 0 ).relPath ).arg( z.key );
        check( bad.isEmpty(), what + QStringLiteral( ": no other sound on a tom key (got %1)" )
                                         .arg( bad.isEmpty() ? QStringLiteral( "none" ) : bad.join( ", " ) ) );
    };
    auto keysIn = [&]( const Plan &p, const QStringList &ser, const QList<int> &want, const QString &what ) {
        QList<int> got;
        bool up = true;
        for( int i = 0; i < ser.size(); ++i ) {
            got << keyOf( p, ser[i] );
            if( i > 0 ) up = up && got[i] > got[i - 1];
        }
        QStringList g;
        for( int k : got ) g << QString::number( k );
        check( up && !got.contains( -1 ), what + QStringLiteral( ": ascending with the marks (got %1)" ).arg( g.join( ' ' ) ) );
        check( got == want, what + QStringLiteral( ": the keys are %1" ).arg( g.join( ' ' ) ) );
    };
    {
        // Pass 1 cannot offer one: no other role has a tom key as a standard key.
        QStringList bad;
        for( int r = (int)Role::Kick; r <= (int)Role::Triangle; ++r )
            for( bool second : { false, true } )
                for( int k : roleKeys( (Role)r, second ) )
                    if( !isTomRole( (Role)r ) && tomKeys.contains( k ) )
                        bad << QStringLiteral( "%1 on %2" ).arg( roleName( (Role)r ) ).arg( k );
        check( bad.isEmpty(), QStringLiteral( "no role but a tom has a tom key among its standard keys (got %1)" )
                                  .arg( bad.isEmpty() ? QStringLiteral( "none" ) : bad.join( ", " ) ) );
    }
    const QStringList someToms = { "Toms/Floor Tom.wav", "Toms/Low Tom.wav", "Toms/Mid Tom.wav" };
    const QStringList closedHats = { "Hats/Chhs.wav", "Hats/Chh.wav", "Hats/Chhl.wav" };
    const QStringList pedalHats  = { "Hats/Phhs.wav", "Hats/Phh.wav", "Hats/Phhl.wav" };
    const QStringList openHats   = { "Hats/Ohhs.wav", "Hats/Ohh.wav", "Hats/Ohhl.wav" };
    const QStringList crashes    = { "Cymbals/Crshs.wav", "Cymbals/Crsh.wav", "Cymbals/Crshl.wav" };
    for( int toms : { 0, 2, 3 } ) {
        const QString kit = QStringLiteral( "%1 toms" ).arg( toms );
        auto withToms = [&]( const Plan &p ) {
            bool ok = true;
            for( int i = 0; i < toms; ++i ) {
                const PlanZone *z = zoneOn( p, tomKeys[i] );
                ok = ok && z && isTomRole( z->role ) && !z->overflow && z->layers[0].relPath == someToms[i];
            }
            for( int i = toms; i < tomKeys.size(); ++i ) ok = ok && !zoneOn( p, tomKeys[i] );
            check( ok, kit + QStringLiteral( ": the toms packed from 41, the other tom keys left empty" ) );
        };
        {
            // A closed hat series and a crash series. On main the short
            // crash took the empty 48 (and, with fewer than two toms, the
            // short and long closed hats 41 and 43).
            QStringList in = someToms.mid( 0, toms );
            in << "My Kit/Kick.wav" << "My Kit/Snare.wav" << closedHats << crashes;
            std::reverse( in.begin(), in.end() );
            const Plan p = planOf( in );
            const QString what = kit + QStringLiteral( ", a closed hat series and a crash series" );
            offTomKeys( p, what );
            withToms( p );
            keysIn( p, closedHats, { 40, 42, 44 }, what + QStringLiteral( ", the closed hats" ) );
            keysIn( p, crashes, { 46, 49, 57 }, what + QStringLiteral( ", the crashes" ) );
        }
        {
            // An open hat series: short down over 45 to 44, long up over 47
            // and 48 to 49 (on main 45 and 47 while they were empty).
            QStringList in = someToms.mid( 0, toms );
            in << "My Kit/Kick.wav" << openHats;
            const Plan p = planOf( in );
            const QString what = kit + QStringLiteral( ", an open hat series" );
            offTomKeys( p, what );
            withToms( p );
            keysIn( p, openHats, { 44, 46, 49 }, what );
        }
        {
            // A pedal hat series: short down over 43 to 42, long up over 45
            // to 46.
            QStringList in = someToms.mid( 0, toms );
            in << "My Kit/Kick.wav" << pedalHats;
            const Plan p = planOf( in );
            const QString what = kit + QStringLiteral( ", a pedal hat series" );
            offTomKeys( p, what );
            withToms( p );
            keysIn( p, pedalHats, { 42, 44, 46 }, what );
        }
        {
            // Unmarked leftovers (plain numbers) search both ways, nearest
            // first, and step over the tom keys too: a second closed hat
            // goes to 40 (41 and 43 are tom keys), a second open hat to 44
            // (45, 47), a third crash to 50 (48). On main: 41, 45 and 48
            // while they were empty.
            QStringList in = someToms.mid( 0, toms );
            in << "My Kit/Kick.wav" << "Hats/Closed Hat 1.wav" << "Hats/Closed Hat 2.wav" << "Hats/Open Hat 1.wav"
               << "Hats/Open Hat 2.wav" << "Cymbals/Crash 1.wav" << "Cymbals/Crash 2.wav" << "Cymbals/Crash 3.wav";
            const Plan p = planOf( in );
            const QString what = kit + QStringLiteral( ", numbered hats and crashes" );
            offTomKeys( p, what );
            withToms( p );
            const int ch2 = keyOf( p, "Hats/Closed Hat 2.wav" ), oh2 = keyOf( p, "Hats/Open Hat 2.wav" ),
                      cr3 = keyOf( p, "Cymbals/Crash 3.wav" );
            check( ch2 == 40 && oh2 == 44 && cr3 == 50 && keyOf( p, "Cymbals/Crash 2.wav" ) == 57,
                   what + QStringLiteral( ": the second closed hat on 40, the second open hat on 44, the third "
                                          "crash on 50 (got %1 %2 %3)" ).arg( ch2 ).arg( oh2 ).arg( cr3 ) );
        }
    }
    {
        // The ticket's example: two toms (41, 43), the closed hat on 42, the
        // pedal hat on 44. The long closed hat goes up over 43, 44 and the
        // empty 45 to 46 (on main it took 45); the short one goes down over 41
        // to 40.
        const Plan p = planOf( { "Toms/Floor Tom.wav", "Toms/Low Tom.wav", "Hats/Chh.wav", "Hats/Phh.wav",
                                 "Hats/Chhl.wav", "Hats/Chhs.wav" } );
        offTomKeys( p, "two toms, a closed hat series beside a pedal hat" );
        keysIn( p, closedHats, { 40, 42, 46 }, "two toms, a closed hat series beside a pedal hat" );
        check( zoneOn( p, 44 ) && zoneOn( p, 44 )->role == Role::PedalHat && !zoneOn( p, 45 ),
               "...the pedal hat keeps 44, and 45 stays empty" );
    }
    {
        // A crowded kit: every hat series and a crash series, no toms. The
        // non-tom keys near the hats run out, so some variants fall back to
        // the other way or the top, as QBX-390's fallback says; pitch order
        // cannot hold for all of them, but the tom keys still stay empty.
        QStringList in = { "My Kit/Kick.wav", "My Kit/Snare.wav" };
        in << closedHats << pedalHats << openHats << crashes;
        const Plan p = planOf( in );
        offTomKeys( p, "a crowded kit with every hat series" );
        bool all = true;
        QStringList got;
        for( const QString &f : in ) {
            all = all && keyOf( p, f ) >= 0;
            got << QStringLiteral( "%1 %2" ).arg( f.section( '/', -1 ).section( '.', 0, 0 ) ).arg( keyOf( p, f ) );
        }
        check( all && p.noKey == 0, QStringLiteral( "...every file of it is mapped (%1)" ).arg( got.join( ", " ) ) );
        for( int k : tomKeys ) check( !zoneOn( p, k ), QStringLiteral( "...and %1 stays empty" ).arg( k ) );
    }

    std::printf( "=== a crowded kit: near home, else on top (QBX-381) ===\n" );
    {
        // A full GM-ish kit: every key 36..48 taken in pass 1, so a second
        // closed hat finds nothing within six keys of 42 but 35 ... and the
        // second kick took that.
        const Plan p = planOf( { "My Kit/Kick 1.wav", "My Kit/Kick 2.wav", "My Kit/Rim.wav", "My Kit/Snare 1.wav",
                                 "My Kit/Snare 2.wav", "My Kit/Clap.wav", "My Kit/Closed Hat 1.wav",
                                 "My Kit/Closed Hat 2.wav", "My Kit/Pedal Hat.wav", "My Kit/Open Hat.wav",
                                 "My Kit/Tom 1.wav", "My Kit/Tom 2.wav", "My Kit/Tom 3.wav", "My Kit/Tom 4.wav",
                                 "My Kit/Tom 5.wav", "My Kit/Texture.wav" } );
        for( int k = 35; k <= 48; ++k )
            check( zoneOn( p, k ) && !zoneOn( p, k )->unclassified, QStringLiteral( "the full kit plays %1" ).arg( k ) );
        const PlanZone *z = zoneOn( p, 82 );
        check( z && z->role == Role::ClosedHat && z->overflow && z->choke == 1 &&
                   z->layers[0].relPath == QLatin1String( "My Kit/Closed Hat 2.wav" ),
               "the second closed hat finds no key nearby: on top, 82, choke 1, overflow" );
        check( zoneOn( p, 83 ) && zoneOn( p, 83 )->unclassified, "...the unclassified file after it, on 83" );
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
        check( zoneOn( p, 40 ) && zoneOn( p, 40 )->role == Role::ClosedHat && zoneOn( p, 40 )->choke == 1 &&
                   zoneOn( p, 40 )->overflow && !zoneOn( p, 41 ),
               "a second closed hat near its key, off the tom keys (40, QBX-392), keeps the choke group" );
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
            "summary|files=4|mapped=4|zones=4|unclassified=1|ambiguous=1|not-one-shot=0|no-free-key=0|skipped=2|by-audio=0|split-by-sound=0",
            "key=35|role=kick|file=My Kit/BD 02.wav|layer=1/1|vel=1-127|rr=0|choke=0|by=bd|overflow",
            "key=36|role=kick|file=My Kit/BD 01.wav|layer=1/1|vel=1-127|rr=0|choke=0|by=bd",
            "key=82|role=-|file=My Kit/Kick Snare.wav|layer=1/1|vel=1-127|rr=0|choke=0|by=kick+snare|ambiguous=kick/snare",
            "key=83|role=-|file=My Kit/Texture.wav|layer=1/1|vel=1-127|rr=0|choke=0|unclassified",
        };
        check( p.report == want, "the report, line for line:\n  " + p.report.join( "\n  " ) );
    }

    std::printf( "\n%s: %d failure(s)\n", gFailures ? "FAILED" : "PASSED", gFailures );
    return gFailures ? 1 : 0;
}
