#include "app/objects/sampler/sdrumkitmap.h"

// The drum-kit-from-folder planner (QBX-351 stage 1). See the header for the
// rules; everything here is generic drum vocabulary and nothing else (the
// author's legal rule of 2026-12-03).
//
// THE REPORT GRAMMAR (assert-drum-map reads it; fields are APPENDED, never
// inserted, like every describe() seam):
//
//   summary|files=N|mapped=M|zones=Z|unclassified=U|ambiguous=A|not-one-shot=L|no-free-key=K|skipped=S
//   key=36|role=kick|file=Kick Deep.wav|layer=1/1|vel=1-127|rr=0|choke=0|by=kick
//   key=35|role=kick|file=BD Punch.wav|layer=1/1|vel=1-127|rr=0|choke=0|by=bd|overflow
//   key=82|role=-|file=Texture.wav|layer=1/1|vel=1-127|rr=0|choke=0|unclassified
//   key=83|role=-|file=Kick Snare Layer.wav|layer=1/1|vel=1-127|rr=0|choke=0|by=kick+snare|ambiguous=kick/snare
//   key=-|role=-|file=Groove Loop.wav|not-one-shot=loop
//   key=-|role=-|file=Pad Long.wav|not-one-shot=2.5s
//   key=-|role=-|file=Extra.wav|no-free-key
//
// Mapped lines come in zone (key) order and layer order, the others by path.

#include <QHash>

#include <algorithm>
#include <set>

namespace sdrumkit {

namespace {

enum class Mod { None, Closed, Open, Pedal, Floor, Low, Mid, High, Long, Mute };

struct Word {
    Role role   = Role::None;
    bool abbrev = false;
};

// THE VOCABULARY. Generic drum words only; abbreviations (abbrev = true) are
// the ones the folder-wide ambiguity rule applies to.
const QHash<QString, Word> &roleWords()
{
    static const QHash<QString, Word> t = {
        { "kick", { Role::Kick, false } },        { "kickdrum", { Role::Kick, false } },
        { "bassdrum", { Role::Kick, false } },    { "kik", { Role::Kick, true } },
        { "kck", { Role::Kick, true } },          { "bd", { Role::Kick, true } },

        { "rim", { Role::SideStick, false } },    { "rimshot", { Role::SideStick, false } },
        { "rimclick", { Role::SideStick, false } }, { "sidestick", { Role::SideStick, false } },
        { "xstick", { Role::SideStick, false } },

        { "snare", { Role::Snare, false } },      { "snaredrum", { Role::Snare, false } },
        { "snr", { Role::Snare, true } },         { "sd", { Role::Snare, true } },

        { "clap", { Role::Clap, false } },        { "handclap", { Role::Clap, false } },
        { "clp", { Role::Clap, true } },          { "cp", { Role::Clap, true } },

        { "closedhat", { Role::ClosedHat, false } }, { "closedhh", { Role::ClosedHat, false } },
        { "chh", { Role::ClosedHat, true } },     { "ch", { Role::ClosedHat, true } },
        { "hhc", { Role::ClosedHat, true } },
        { "openhat", { Role::OpenHat, false } },  { "openhh", { Role::OpenHat, false } },
        { "ohh", { Role::OpenHat, true } },       { "oh", { Role::OpenHat, true } },
        { "hho", { Role::OpenHat, true } },
        { "pedalhat", { Role::PedalHat, false } }, { "pedalhh", { Role::PedalHat, false } },
        { "foothat", { Role::PedalHat, false } }, { "phh", { Role::PedalHat, true } },

        { "floortom", { Role::TomFloor, false } },
        { "ft", { Role::TomFloor, true } },       { "lt", { Role::TomLow, true } },
        { "mt", { Role::TomMid, true } },         { "ht", { Role::TomHigh, true } },

        { "crash", { Role::Crash, false } },      { "crsh", { Role::Crash, true } },
        { "ride", { Role::Ride, false } },        { "rd", { Role::Ride, true } },
        { "ridebell", { Role::RideBell, false } },
        { "china", { Role::China, false } },
        { "splash", { Role::Splash, false } },    { "spl", { Role::Splash, true } },

        { "tambourine", { Role::Tambourine, false } }, { "tambo", { Role::Tambourine, false } },
        { "tamb", { Role::Tambourine, true } },
        { "cowbell", { Role::Cowbell, false } },  { "cb", { Role::Cowbell, true } },
        { "vibraslap", { Role::Vibraslap, false } },
        { "bongo", { Role::Bongo, false } },
        { "conga", { Role::Conga, false } },
        { "timbale", { Role::Timbale, false } },
        { "agogo", { Role::Agogo, false } },
        { "cabasa", { Role::Cabasa, false } },
        { "shaker", { Role::Shaker, false } },    { "maracas", { Role::Shaker, false } },
        { "maraca", { Role::Shaker, false } },    { "shk", { Role::Shaker, true } },
        { "whistle", { Role::Whistle, false } },
        { "guiro", { Role::Guiro, false } },
        { "clave", { Role::Claves, false } },     { "claves", { Role::Claves, false } },
        { "woodblock", { Role::Woodblock, false } },
        { "cuica", { Role::Cuica, false } },
        { "triangle", { Role::Triangle, false } },
    };
    return t;
}

// Words that need a modifier or a partner to name one role.
const QSet<QString> &hatWords()
{
    static const QSet<QString> t = { "hat", "hihat", "hh" };
    return t;
}
const QSet<QString> &abbrevHatWords()
{
    static const QSet<QString> t = { "hh" };
    return t;
}
bool isTomWord( const QString &w ) { return w == QLatin1String( "tom" ); }
bool isCymbalWord( const QString &w )
{
    return w == QLatin1String( "cymbal" ) || w == QLatin1String( "cym" );
}
bool isBellWord( const QString &w ) { return w == QLatin1String( "bell" ); }

const QHash<QString, Mod> &modifiers()
{
    static const QHash<QString, Mod> t = {
        { "closed", Mod::Closed }, { "close", Mod::Closed }, { "cls", Mod::Closed },
        { "open", Mod::Open },     { "opn", Mod::Open },
        { "pedal", Mod::Pedal },   { "ped", Mod::Pedal },     { "foot", Mod::Pedal },
        { "floor", Mod::Floor },   { "flr", Mod::Floor },
        { "low", Mod::Low },       { "lo", Mod::Low },
        { "mid", Mod::Mid },       { "middle", Mod::Mid },
        { "high", Mod::High },     { "hi", Mod::High },
        { "long", Mod::Long },
        { "mute", Mod::Mute },     { "muted", Mod::Mute },
    };
    return t;
}

// Velocity words, softest first.
const QHash<QString, int> &velocityWords()
{
    static const QHash<QString, int> t = {
        { "soft", 1 }, { "light", 1 }, { "medium", 2 }, { "med", 2 }, { "hard", 3 }, { "loud", 3 },
    };
    return t;
}
bool isVelocityMarker( const QString &w )
{
    return w == QLatin1String( "v" ) || w == QLatin1String( "vel" ) ||
           w == QLatin1String( "velo" ) || w == QLatin1String( "velocity" );
}
bool isRoundRobinMarker( const QString &w )
{
    return w == QLatin1String( "rr" ) || w == QLatin1String( "alt" ) ||
           w == QLatin1String( "var" );
}
bool isLoopWord( const QString &w )
{
    return w == QLatin1String( "loop" ) || w == QLatin1String( "loops" );
}

// Two adjacent words that are one: "bass drum", "hi hat", "side stick", ...
QString compoundOf( const QString &a, const QString &b )
{
    static const QHash<QString, QString> t = {
        { "bass drum", "bassdrum" },   { "kick drum", "kickdrum" },   { "snare drum", "snaredrum" },
        { "hi hat", "hihat" },         { "high hat", "hihat" },       { "hi hats", "hihat" },
        { "side stick", "sidestick" }, { "cross stick", "xstick" },   { "rim shot", "rimshot" },
        { "cow bell", "cowbell" },     { "wood block", "woodblock" }, { "ride bell", "ridebell" },
        { "hand clap", "handclap" },   { "floor tom", "floortom" },
    };
    return t.value( a + QLatin1Char( ' ' ) + b );
}

bool isNumber( const QString &w )
{
    if( w.isEmpty() ) return false;
    for( QChar c : w )
        if( !c.isDigit() ) return false;
    return true;
}

// A plural the vocabulary knows in the singular ("kicks", "crashes").
QString singular( const QString &w )
{
    auto known = [&]( const QString &s ) {
        return roleWords().contains( s ) || hatWords().contains( s ) || isTomWord( s ) ||
               isCymbalWord( s ) || isBellWord( s );
    };
    if( known( w ) ) return w;
    if( w.endsWith( QLatin1String( "es" ) ) && known( w.left( w.size() - 2 ) ) )
        return w.left( w.size() - 2 );
    if( w.endsWith( QLatin1Char( 's' ) ) && known( w.left( w.size() - 1 ) ) )
        return w.left( w.size() - 1 );
    return w;
}

// Is `w` a word this planner understands (the abbreviation rule ignores those)?
bool isVocabulary( const QString &w )
{
    // The partners of the compounds, and drum words that name no role.
    static const QSet<QString> partners = { "bass", "drum", "side", "cross", "stick", "cow",
                                            "wood", "block", "hand", "shot", "choke", "kit" };
    const QString s = singular( w );
    return roleWords().contains( s ) || hatWords().contains( s ) || isTomWord( s ) ||
           isCymbalWord( s ) || isBellWord( s ) || modifiers().contains( w ) ||
           velocityWords().contains( w ) || isVelocityMarker( w ) || isRoundRobinMarker( w ) ||
           isLoopWord( w ) || partners.contains( w );
}

// Split a path into its segments' words, the compounds joined.
QStringList wordsOf( const QString &segment )
{
    const QStringList raw = tokens( segment );
    QStringList out;
    for( int i = 0; i < raw.size(); ++i ) {
        if( i + 1 < raw.size() ) {
            const QString c = compoundOf( raw[i], raw[i + 1] );
            if( !c.isEmpty() ) {
                out << c;
                ++i;
                continue;
            }
        }
        out << raw[i];
    }
    return out;
}

QString stripExtension( const QString &name )
{
    const int dot = name.lastIndexOf( QLatin1Char( '.' ) );
    return dot > 0 ? name.left( dot ) : name;
}

// What one set of words says.
struct Reading {
    QList<Role> roles;          // distinct, in the order found
    QStringList by;             // the deciding words
    bool        abbrevOnly = true;
    QString     abbrev;         // an abbreviation that decided (for the folder rule)
    bool        ambiguous = false;
    QStringList candidates;
    QString     ambiguousWhy;
    bool        second  = false;
    bool        genericHat = false;
    bool        any() const { return ambiguous || !roles.isEmpty(); }
};

void addRole( Reading &r, Role role, const QString &word, bool abbrev )
{
    if( !r.roles.contains( role ) ) r.roles << role;
    if( !r.by.contains( word ) ) r.by << word;
    if( !abbrev ) r.abbrevOnly = false;
    else if( r.abbrev.isEmpty() ) r.abbrev = word;
}

Reading read( const QStringList &words, const std::set<Mod> &extraMods )
{
    Reading r;
    std::set<Mod> mods = extraMods;
    bool hatWord = false, tomWord = false, cymbal = false, bell = false;
    QString hatSpelling, tomSpelling;
    QList<QPair<Word, QString>> hits;
    for( const QString &w0 : words ) {
        const QString w = singular( w0 );
        if( modifiers().contains( w0 ) ) {
            mods.insert( modifiers().value( w0 ) );
            continue;
        }
        if( roleWords().contains( w ) ) {
            hits.append( { roleWords().value( w ), w0 } );
            continue;
        }
        if( hatWords().contains( w ) ) {
            hatWord     = true;
            hatSpelling = w0;
            continue;
        }
        if( isTomWord( w ) ) {
            tomWord     = true;
            tomSpelling = w0;
            continue;
        }
        if( isCymbalWord( w ) ) cymbal = true;
        if( isBellWord( w ) ) bell = true;
    }

    // Hats: an abbreviation names its own; a hat word takes its modifier.
    QList<Role> hats;
    for( const auto &h : hits )
        if( ( h.first.role == Role::ClosedHat || h.first.role == Role::OpenHat ||
              h.first.role == Role::PedalHat ) && !hats.contains( h.first.role ) )
            hats << h.first.role;
    if( hatWord ) {
        if( mods.count( Mod::Open ) && !hats.contains( Role::OpenHat ) ) hats << Role::OpenHat;
        if( mods.count( Mod::Pedal ) && !hats.contains( Role::PedalHat ) ) hats << Role::PedalHat;
        if( mods.count( Mod::Closed ) && !hats.contains( Role::ClosedHat ) ) hats << Role::ClosedHat;
        if( hats.isEmpty() ) {
            hats << Role::ClosedHat;
            r.genericHat = true;
        }
    }
    if( hats.size() > 1 ) {
        r.ambiguous = true;
        for( Role h : hats ) r.candidates << roleName( h );
        r.ambiguousWhy = QStringLiteral( "contradicting hat words" );
        return r;
    }

    for( const auto &h : hits ) addRole( r, h.first.role, h.second, h.first.abbrev );
    if( hatWord && !hats.isEmpty() && !r.roles.contains( hats.first() ) )
        addRole( r, hats.first(), hatSpelling, abbrevHatWords().contains( singular( hatSpelling ) ) );

    // Toms: the word takes its modifier.
    if( tomWord ) {
        Role t = Role::Tom;
        const bool lo = mods.count( Mod::Low ), hi = mods.count( Mod::High );
        if( mods.count( Mod::Floor ) ) t = Role::TomFloor;
        else if( lo && hi ) {
            r.ambiguous = true;
            r.candidates << roleName( Role::TomLow ) << roleName( Role::TomHigh );
            r.ambiguousWhy = QStringLiteral( "low and high" );
            return r;
        } else if( lo ) t = Role::TomLow;
        else if( mods.count( Mod::Mid ) ) t = Role::TomMid;
        else if( hi ) t = Role::TomHigh;
        addRole( r, t, tomSpelling, false );
    }

    // A ride word and a bell word are the ride's bell.
    if( bell && r.roles.contains( Role::Ride ) ) {
        r.roles.removeAll( Role::Ride );
        addRole( r, Role::RideBell, QStringLiteral( "bell" ), false );
        bell = false;
    }

    if( r.roles.size() > 1 ) {
        r.ambiguous = true;
        for( Role x : r.roles ) r.candidates << roleName( x );
        r.ambiguousWhy = r.by.join( QLatin1Char( '+' ) );
        return r;
    }
    if( r.roles.isEmpty() ) {
        // Words that name no single role on their own.
        if( bell ) {
            r.ambiguous  = true;
            r.candidates << roleName( Role::RideBell ) << roleName( Role::Cowbell );
            r.ambiguousWhy = QStringLiteral( "bell" );
        } else if( cymbal ) {
            r.ambiguous  = true;
            r.candidates << roleName( Role::Crash ) << roleName( Role::Ride );
            r.ambiguousWhy = QStringLiteral( "cymbal" );
        }
        return r;
    }

    // The pair's other key.
    const Role role = r.roles.first();
    switch( role ) {
    case Role::Bongo: case Role::Conga: case Role::Timbale: case Role::Agogo:
    case Role::Woodblock:
        r.second = mods.count( Mod::Low );
        break;
    case Role::TomFloor:
        r.second = mods.count( Mod::High );
        break;
    case Role::Whistle: case Role::Guiro:
        r.second = mods.count( Mod::Long );
        break;
    case Role::Cuica: case Role::Triangle:
        r.second = mods.count( Mod::Mute );
        break;
    default:
        break;
    }
    return r;
}

std::set<Mod> modsOf( const QStringList &words )
{
    std::set<Mod> m;
    for( const QString &w : words )
        if( modifiers().contains( w ) ) m.insert( modifiers().value( w ) );
    return m;
}

// The longer non-vocabulary word in the folder that `abbrev` may stand for.
QString collidingWord( const QString &abbrev, const FolderContext &ctx )
{
    QStringList hits;
    for( const QString &t : ctx.tokens )
        if( t.size() > abbrev.size() && t.startsWith( abbrev ) && !isNumber( t ) &&
            !isVocabulary( t ) )
            hits << t;
    hits.sort();
    return hits.isEmpty() ? QString() : hits.first();
}

int pathCompare( const QString &a, const QString &b )
{
    const int c = QString::compare( a, b, Qt::CaseInsensitive );
    return c != 0 ? c : QString::compare( a, b, Qt::CaseSensitive );
}

QString secondsText( double s )
{
    return QString::number( s, 'f', 1 ) + QLatin1Char( 's' );
}

}  // namespace

// ================================================================= roles ====

QString roleName( Role role )
{
    switch( role ) {
    case Role::None:       return QStringLiteral( "-" );
    case Role::Kick:       return QStringLiteral( "kick" );
    case Role::SideStick:  return QStringLiteral( "side-stick" );
    case Role::Snare:      return QStringLiteral( "snare" );
    case Role::Clap:       return QStringLiteral( "clap" );
    case Role::ClosedHat:  return QStringLiteral( "closed-hat" );
    case Role::PedalHat:   return QStringLiteral( "pedal-hat" );
    case Role::OpenHat:    return QStringLiteral( "open-hat" );
    case Role::TomFloor:   return QStringLiteral( "floor-tom" );
    case Role::TomLow:     return QStringLiteral( "low-tom" );
    case Role::Tom:        return QStringLiteral( "tom" );
    case Role::TomMid:     return QStringLiteral( "mid-tom" );
    case Role::TomHigh:    return QStringLiteral( "high-tom" );
    case Role::Crash:      return QStringLiteral( "crash" );
    case Role::Ride:       return QStringLiteral( "ride" );
    case Role::RideBell:   return QStringLiteral( "ride-bell" );
    case Role::China:      return QStringLiteral( "china" );
    case Role::Splash:     return QStringLiteral( "splash" );
    case Role::Tambourine: return QStringLiteral( "tambourine" );
    case Role::Cowbell:    return QStringLiteral( "cowbell" );
    case Role::Vibraslap:  return QStringLiteral( "vibraslap" );
    case Role::Bongo:      return QStringLiteral( "bongo" );
    case Role::Conga:      return QStringLiteral( "conga" );
    case Role::Timbale:    return QStringLiteral( "timbale" );
    case Role::Agogo:      return QStringLiteral( "agogo" );
    case Role::Cabasa:     return QStringLiteral( "cabasa" );
    case Role::Shaker:     return QStringLiteral( "shaker" );
    case Role::Whistle:    return QStringLiteral( "whistle" );
    case Role::Guiro:      return QStringLiteral( "guiro" );
    case Role::Claves:     return QStringLiteral( "claves" );
    case Role::Woodblock:  return QStringLiteral( "woodblock" );
    case Role::Cuica:      return QStringLiteral( "cuica" );
    case Role::Triangle:   return QStringLiteral( "triangle" );
    }
    return QStringLiteral( "-" );
}

QVector<int> roleKeys( Role role, bool second )
{
    QVector<int> k;
    switch( role ) {
    case Role::None:       break;
    case Role::Kick:       k = { 36, 35 }; break;
    case Role::SideStick:  k = { 37 }; break;
    case Role::Snare:      k = { 38, 40 }; break;
    case Role::Clap:       k = { 39 }; break;
    case Role::ClosedHat:  k = { 42 }; break;
    case Role::PedalHat:   k = { 44 }; break;
    case Role::OpenHat:    k = { 46 }; break;
    case Role::TomFloor:   k = { 41, 43 }; break;
    case Role::TomLow:     k = { 45, 43 }; break;
    case Role::Tom:        k = { 45, 47, 48 }; break;
    case Role::TomMid:     k = { 47, 48 }; break;
    case Role::TomHigh:    k = { 50, 48 }; break;
    case Role::Crash:      k = { 49, 57 }; break;
    case Role::Ride:       k = { 51, 59 }; break;
    case Role::RideBell:   k = { 53 }; break;
    case Role::China:      k = { 52 }; break;
    case Role::Splash:     k = { 55 }; break;
    case Role::Tambourine: k = { 54 }; break;
    case Role::Cowbell:    k = { 56 }; break;
    case Role::Vibraslap:  k = { 58 }; break;
    case Role::Bongo:      k = { 60, 61 }; break;
    case Role::Conga:      k = { 63, 64, 62 }; break;
    case Role::Timbale:    k = { 65, 66 }; break;
    case Role::Agogo:      k = { 67, 68 }; break;
    case Role::Cabasa:     k = { 69 }; break;
    case Role::Shaker:     k = { 70 }; break;
    case Role::Whistle:    k = { 71, 72 }; break;
    case Role::Guiro:      k = { 73, 74 }; break;
    case Role::Claves:     k = { 75 }; break;
    case Role::Woodblock:  k = { 76, 77 }; break;
    case Role::Cuica:      k = { 79, 78 }; break;
    case Role::Triangle:   k = { 81, 80 }; break;
    }
    if( second && k.size() >= 2 ) std::swap( k[0], k[1] );
    return k;
}

int roleChoke( Role role )
{
    return ( role == Role::ClosedHat || role == Role::PedalHat || role == Role::OpenHat ) ? 1 : 0;
}

// ================================================================ tokens ====

QStringList tokens( const QString &segment )
{
    QStringList out;
    QString     cur;
    auto flush = [&] {
        if( !cur.isEmpty() ) out << cur.toLower();
        cur.clear();
    };
    for( int i = 0; i < segment.size(); ++i ) {
        const QChar c = segment[i];
        if( !c.isLetterOrNumber() ) {
            flush();
            continue;
        }
        if( !cur.isEmpty() ) {
            const QChar p = segment[i - 1];
            const bool digitEdge = p.isDigit() != c.isDigit();
            const bool camel     = p.isLower() && c.isUpper();
            // "HHClosed": the C starts a word when a lower case letter follows.
            const bool acronymEnd = p.isUpper() && c.isUpper() && i + 1 < segment.size() &&
                                    segment[i + 1].isLower();
            if( digitEdge || camel || acronymEnd ) flush();
        }
        cur += c;
    }
    flush();
    return out;
}

FolderContext FolderContext::of( const QStringList &relPaths )
{
    FolderContext ctx;
    for( const QString &p : relPaths ) {
        const QStringList segs = p.split( QLatin1Char( '/' ), Qt::SkipEmptyParts );
        for( int i = 0; i < segs.size(); ++i ) {
            const QString s = i + 1 == segs.size() ? stripExtension( segs[i] ) : segs[i];
            for( const QString &t : sdrumkit::tokens( s ) ) ctx.tokens.insert( t );
        }
    }
    return ctx;
}

// ============================================================== classify ====

Classification classify( const QString &relPath, const FolderContext &ctx )
{
    Classification c;
    QStringList segs = relPath.split( QLatin1Char( '/' ), Qt::SkipEmptyParts );
    if( segs.isEmpty() ) return c;
    const QString     file  = stripExtension( segs.takeLast() );
    const QStringList words = wordsOf( file );

    // Numbers and velocity tags: the file name's alone.
    QStringList stemWords;
    for( int i = 0; i < words.size(); ++i ) {
        const QString &w = words[i];
        if( isLoopWord( w ) ) c.loop = true;
        if( ( isVelocityMarker( w ) || isRoundRobinMarker( w ) ) && i + 1 < words.size() &&
            isNumber( words[i + 1] ) ) {
            const int n = words[i + 1].toInt();
            if( isVelocityMarker( w ) ) c.velRank = n;
            else c.number = n;
            ++i;
            continue;
        }
        if( velocityWords().contains( w ) ) {
            c.velRank = velocityWords().value( w );
            continue;
        }
        if( isNumber( w ) ) {
            // The LAST number is the variant's; an earlier one stays in the stem.
            if( c.number >= 0 ) stemWords << QString::number( c.number );
            c.number = w.toInt();
            continue;
        }
        stemWords << w;
    }
    for( const QString &s : segs )
        for( const QString &t : tokens( s ) )
            if( isLoopWord( t ) ) c.loop = true;
    c.stem = segs.join( QLatin1Char( '/' ) ) + QLatin1Char( '/' ) + stemWords.join( QLatin1Char( ' ' ) );

    // The file name first; then each folder, nearest first, with the file
    // name's modifiers still applying.
    Reading r = read( words, {} );
    double  scale = 1.0;
    if( !r.any() ) {
        const std::set<Mod> fileMods = modsOf( words );
        for( int i = segs.size() - 1; i >= 0 && !r.any(); --i ) {
            r     = read( wordsOf( segs[i] ), fileMods );
            scale = 0.75;
        }
    }
    if( r.ambiguous ) {
        c.ambiguous  = true;
        c.candidates = r.candidates;
        c.by         = r.ambiguousWhy;
        return c;
    }
    if( r.roles.isEmpty() ) return c;

    // THE ABBREVIATION RULE: "ch" means a hat only in a folder that has no
    // other word it could be short for.
    if( r.abbrevOnly && !r.abbrev.isEmpty() ) {
        const QString other = collidingWord( r.abbrev, ctx );
        if( !other.isEmpty() ) {
            c.ambiguous  = true;
            c.candidates = QStringList{ roleName( r.roles.first() ), other };
            c.by         = QStringLiteral( "%1 (the folder also has \"%2\")" ).arg( r.abbrev, other );
            return c;
        }
    }

    c.role       = r.roles.first();
    c.second     = r.second;
    c.by         = r.by.join( QLatin1Char( '+' ) );
    c.confidence = ( r.genericHat ? 0.7 : r.abbrevOnly ? 0.8 : 1.0 ) * scale;
    c.hatOnly    = r.genericHat;
    return c;
}

// ================================================================== plan ====

namespace {

struct Item {
    Input          in;
    Classification c;
    bool           byAudio = false;
    bool           splitBySound = false;   // QBX-366
    QString        nameAmbiguous;
};

// The tom keys low to high, as (role, second) pairs roleKeys puts first.
struct TomRung {
    Role role;
    bool second;
};
const TomRung kTomLadder[] = { { Role::TomFloor, false }, { Role::TomFloor, true },
                               { Role::TomLow, false },   { Role::TomMid, false },
                               { Role::TomHigh, true },   { Role::TomHigh, false } };

struct Group {
    Role         role   = Role::None;
    bool         second = false;
    QString      stem;
    QList<Item>  items;
};

}  // namespace

Plan plan( const QVector<Input> &inputsIn, const Options &options, int skipped )
{
    QVector<Input> inputs = inputsIn;
    std::stable_sort( inputs.begin(), inputs.end(), []( const Input &a, const Input &b ) {
        return pathCompare( a.relPath, b.relPath ) < 0;
    } );
    QStringList paths;
    for( const Input &i : inputs ) paths << i.relPath;
    const FolderContext ctx = FolderContext::of( paths );

    Plan p;
    QStringList tail;   // the lines of files that are not mapped, by path
    QList<Group> groups;
    QList<Item>  loose;  // unclassified and ambiguous, by path
    QList<Item> items;
    for( const Input &in : inputs ) {
        Item it{ in, classify( in.relPath, ctx ) };
        if( it.c.loop || ( in.seconds >= 0.0 && in.seconds > options.maxSeconds ) ) {
            ++p.notOneShot;
            tail << QStringLiteral( "key=-|role=%1|file=%2|not-one-shot=%3" )
                        .arg( roleName( it.c.role ), in.relPath,
                              it.c.loop ? QStringLiteral( "loop" ) : secondsText( in.seconds ) );
            continue;
        }
        // A NAME THAT SAYS ONLY HAT (QBX-366): still a hat by its name, and
        // its decay decides closed or open. A name with open, closed or pedal
        // in it is not hatOnly, so it keeps its own word.
        if( options.audio && it.c.hatOnly && ( in.hat == Role::ClosedHat || in.hat == Role::OpenHat ) ) {
            it.c.role       = in.hat;
            it.splitBySound = true;
            ++p.splitBySound;
        }
        // THE AUDIO FALLBACK: only for a name below the threshold, and for an
        // ambiguous one only within its own candidates.
        if( options.audio && in.analysed && in.audio != Role::None &&
            it.c.confidence < options.audioBelow &&
            ( !it.c.ambiguous || it.c.candidates.contains( roleName( in.audio ) ) ) ) {
            if( it.c.ambiguous ) it.nameAmbiguous = it.c.candidates.join( QLatin1Char( '/' ) );
            it.byAudio     = true;
            it.c.role      = in.audio;
            it.c.ambiguous = false;
            it.c.candidates.clear();
            it.c.second  = false;
            it.c.by.clear();
            it.c.velRank = 0;
            it.c.number  = -1;
            it.c.stem    = QString( QChar( 1 ) ) + in.relPath;   // a group of its own: no name has a U+0001
            ++p.byAudio;
        }
        items << it;
    }

    // Toms placed by their sound, two or more: spread over the tom keys by
    // pitch, lowest first.
    {
        QList<int> toms;
        for( int i = 0; i < items.size(); ++i )
            if( items[i].byAudio && items[i].c.role == Role::Tom ) toms << i;
        std::stable_sort( toms.begin(), toms.end(), [&]( int a, int b ) {
            return items[a].in.pitch < items[b].in.pitch;
        } );
        const int n = toms.size(), rungs = (int)( sizeof kTomLadder / sizeof kTomLadder[0] );
        for( int r = 0; n >= 2 && r < n; ++r ) {
            const int at = std::min( rungs - 1, ( r * ( rungs - 1 ) + ( n - 1 ) / 2 ) / ( n - 1 ) );
            items[toms[r]].c.role   = kTomLadder[at].role;
            items[toms[r]].c.second = kTomLadder[at].second;
        }
    }

    for( const Item &it : items ) {
        if( it.c.ambiguous ) {
            ++p.ambiguous;
            loose << it;
            continue;
        }
        if( it.c.role == Role::None ) {
            ++p.unclassified;
            loose << it;
            continue;
        }
        bool found = false;
        for( Group &g : groups ) {
            if( g.role == it.c.role && g.second == it.c.second && g.stem == it.c.stem ) {
                g.items << it;
                found = true;
                break;
            }
        }
        if( !found ) groups << Group{ it.c.role, it.c.second, it.c.stem, { it } };
    }

    // Groups in the order of their role's first key, then of their first path.
    std::stable_sort( groups.begin(), groups.end(), []( const Group &a, const Group &b ) {
        const int ka = roleKeys( a.role, a.second ).value( 0 );
        const int kb = roleKeys( b.role, b.second ).value( 0 );
        if( ka != kb ) return ka < kb;
        return pathCompare( a.items.first().in.relPath, b.items.first().in.relPath ) < 0;
    } );

    QSet<int> taken;
    QList<int> freeKeys;
    for( int k = 82; k <= 127; ++k ) freeKeys << k;
    for( int k = 34; k >= 0; --k ) freeKeys << k;
    auto nextFree = [&]() -> int {
        while( !freeKeys.isEmpty() ) {
            const int k = freeKeys.takeFirst();
            if( !taken.contains( k ) ) return k;
        }
        return -1;
    };

    // Each group, in chunks of four layers: the role's keys first, the rest
    // on free keys once every role has had its own.
    struct Pending {
        PlanZone zone;
        QList<Item> items;
    };
    QList<Pending> overflow;
    for( Group &g : groups ) {
        std::stable_sort( g.items.begin(), g.items.end(), []( const Item &a, const Item &b ) {
            if( a.c.velRank != b.c.velRank ) return a.c.velRank < b.c.velRank;
            if( a.c.number != b.c.number ) return a.c.number < b.c.number;
            return pathCompare( a.in.relPath, b.in.relPath ) < 0;
        } );
        bool velocity = false;
        for( const Item &it : g.items ) velocity = velocity || it.c.velRank > 0;
        for( int at = 0; at < g.items.size(); at += 4 ) {
            const QList<Item> chunk = g.items.mid( at, 4 );
            PlanZone z;
            z.role  = g.role;
            z.choke = roleChoke( g.role );
            z.by    = chunk.first().c.by;
            if( chunk.first().byAudio ) {
                z.byAudio       = true;
                z.features      = chunk.first().in.features;
                z.nameAmbiguous = chunk.first().nameAmbiguous;
            }
            if( velocity ) {
                QList<int> ranks;
                for( const Item &it : chunk )
                    if( !ranks.contains( it.c.velRank ) ) ranks << it.c.velRank;
                const int n = ranks.size();
                for( const Item &it : chunk ) {
                    const int band = ranks.indexOf( it.c.velRank );
                    int shared = 0;
                    for( const Item &o : chunk ) shared += o.c.velRank == it.c.velRank ? 1 : 0;
                    PlanLayer l;
                    l.relPath = it.in.relPath;
                    l.velLo   = band == 0 ? 1 : 128 * band / n;
                    l.velHi   = 128 * ( band + 1 ) / n - 1;
                    l.rrGroup = shared > 1 ? band + 1 : 0;
                    l.splitBySound = it.splitBySound;
                    l.features     = it.splitBySound ? it.in.features : QString();
                    z.layers << l;
                }
            } else {
                for( const Item &it : chunk ) {
                    PlanLayer l;
                    l.relPath = it.in.relPath;
                    l.rrGroup = chunk.size() > 1 ? 1 : 0;
                    l.splitBySound = it.splitBySound;
                    l.features     = it.splitBySound ? it.in.features : QString();
                    z.layers << l;
                }
            }
            const QVector<int> keys = roleKeys( g.role, g.second );
            for( int i = 0; i < keys.size(); ++i ) {
                if( taken.contains( keys[i] ) ) continue;
                z.key      = keys[i];
                z.overflow = i > 0;
                break;
            }
            if( z.key < 0 ) {
                z.overflow = true;
                overflow << Pending{ z, chunk };
                continue;
            }
            taken.insert( z.key );
            p.zones << z;
        }
    }
    QStringList noKeyLines;
    for( Pending &o : overflow ) {
        o.zone.key = nextFree();
        if( o.zone.key < 0 ) {
            for( const PlanLayer &l : o.zone.layers ) {
                ++p.noKey;
                noKeyLines << QStringLiteral( "key=-|role=%1|file=%2|no-free-key" )
                                  .arg( roleName( o.zone.role ), l.relPath );
            }
            continue;
        }
        taken.insert( o.zone.key );
        p.zones << o.zone;
    }
    // What is not classified, each file on its own key, by path.
    for( const Item &it : loose ) {
        PlanZone z;
        z.unclassified = !it.c.ambiguous;
        z.ambiguous    = it.c.ambiguous;
        z.by           = it.c.by;
        PlanLayer l;
        l.relPath = it.in.relPath;
        z.layers << l;
        z.key = nextFree();
        if( z.key < 0 ) {
            ++p.noKey;
            noKeyLines << QStringLiteral( "key=-|role=-|file=%1|no-free-key" ).arg( l.relPath );
            continue;
        }
        z.candidates = it.c.candidates.join( QLatin1Char( '/' ) );
        taken.insert( z.key );
        p.zones << z;
    }
    std::stable_sort( p.zones.begin(), p.zones.end(),
                      []( const PlanZone &a, const PlanZone &b ) { return a.key < b.key; } );

    QStringList lines;
    for( const PlanZone &z : p.zones ) {
        for( int i = 0; i < z.layers.size(); ++i ) {
            const PlanLayer &l = z.layers[i];
            // Concatenated, not .arg()-chained: a file name may hold a '%'.
            QString line = QStringLiteral( "key=" ) + QString::number( z.key ) +
                           QStringLiteral( "|role=" ) + roleName( z.role ) +
                           QStringLiteral( "|file=" ) + l.relPath +
                           QStringLiteral( "|layer=" ) + QString::number( i + 1 ) + QLatin1Char( '/' ) +
                           QString::number( z.layers.size() ) +
                           QStringLiteral( "|vel=" ) + QString::number( l.velLo ) + QLatin1Char( '-' ) +
                           QString::number( l.velHi ) +
                           QStringLiteral( "|rr=" ) + QString::number( l.rrGroup ) +
                           QStringLiteral( "|choke=" ) + QString::number( z.choke );
            if( !z.by.isEmpty() ) line += QStringLiteral( "|by=" ) + z.by;
            if( z.overflow ) line += QStringLiteral( "|overflow" );
            if( z.unclassified ) line += QStringLiteral( "|unclassified" );
            if( z.ambiguous ) line += QStringLiteral( "|ambiguous=" ) + z.candidates;
            // Stage 2's fields, APPENDED: the role came from the sound.
            if( z.byAudio ) {
                line += QStringLiteral( "|by-audio|features=" ) + z.features;
                if( !z.nameAmbiguous.isEmpty() )
                    line += QStringLiteral( "|name-ambiguous=" ) + z.nameAmbiguous;
            }
            // QBX-366's, APPENDED after them: a hat name split by its decay.
            if( l.splitBySound )
                line += QStringLiteral( "|split-by-sound|features=" ) + l.features;
            lines << line;
            ++p.mapped;
        }
    }
    tail << noKeyLines;
    std::stable_sort( tail.begin(), tail.end(), []( const QString &a, const QString &b ) {
        const int fa = a.indexOf( QLatin1String( "|file=" ) );
        const int fb = b.indexOf( QLatin1String( "|file=" ) );
        return pathCompare( a.mid( fa ), b.mid( fb ) ) < 0;
    } );

    p.report << QStringLiteral( "summary|files=%1|mapped=%2|zones=%3|unclassified=%4|ambiguous=%5|"
                                "not-one-shot=%6|no-free-key=%7|skipped=%8|by-audio=%9" )
                    .arg( inputs.size() ).arg( p.mapped ).arg( p.zones.size() ).arg( p.unclassified )
                    .arg( p.ambiguous ).arg( p.notOneShot ).arg( p.noKey ).arg( skipped )
                    .arg( p.byAudio )
                + QStringLiteral( "|split-by-sound=" ) + QString::number( p.splitBySound );
    p.report << lines << tail;
    return p;
}

}  // namespace sdrumkit
