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
#include <cstdlib>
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
        // QBX-389: the side stick's short forms ("ss" alone is too short to
        // be safe beside other words, so it is not one).
        { "sst", { Role::SideStick, true } },     { "sstk", { Role::SideStick, true } },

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

// The partners of the compounds, and drum words that name no role.
const QSet<QString> &partnerWords()
{
    static const QSet<QString> t = { "bass", "drum", "side", "cross", "stick", "cow",
                                     "wood", "block", "hand", "shot", "choke", "kit" };
    return t;
}

// Is `w` itself a word of the vocabulary, as written (no plural, no suffix)?
bool isExactVocabulary( const QString &w )
{
    return roleWords().contains( w ) || hatWords().contains( w ) || isTomWord( w ) ||
           isCymbalWord( w ) || isBellWord( w ) || modifiers().contains( w ) ||
           velocityWords().contains( w ) || isVelocityMarker( w ) || isRoundRobinMarker( w ) ||
           isLoopWord( w ) || partnerWords().contains( w );
}

// ===================================================== QBX-389: glued words
//
// THE VARIANT SUFFIX: a token that is a STEM, at least three letters long,
// followed by a run of ONE variant letter, one to three times, is that stem
// plus a variant ("timbalell", "bongoh", "ohhl", "bassdrumh"). The stem must be
// a word that names a role on its own (a role word or abbreviation, `tom`, a
// hat word), and the remainder must be nothing but the variant letters, so
// ordinary words are never split ("hall", "shell", "dull": no stem).
//   - the hats and cymbals: `s` short, `l` long (variant -n / +n); `s` only
//     after an ABBREVIATION ("ohhs"), since after a full word it is a plural
//     ("hats", "rides");
//   - every other role (the pitched ones): `l` lower, `h` higher (-n / +n),
//     so lll < ll < l < plain < h < hh < hhh.
bool isMetal( Role r )
{
    switch( r ) {
    case Role::ClosedHat: case Role::OpenHat: case Role::PedalHat: case Role::Crash:
    case Role::Ride: case Role::RideBell: case Role::China: case Role::Splash:
        return true;
    default:
        return false;
    }
}

bool splitVariant( const QString &t, QString *stem, int *variant )
{
    const int kMinStem = 3, kMaxRun = 3;
    if( t.size() < kMinStem + 1 ) return false;
    const QChar c = t.back();
    if( c != QLatin1Char( 'h' ) && c != QLatin1Char( 'l' ) && c != QLatin1Char( 's' ) ) return false;
    int run = 0;
    while( run < t.size() && t[t.size() - 1 - run] == c ) ++run;
    for( int n = std::min( run, kMaxRun ); n >= 1; --n ) {
        const QString s = t.left( t.size() - n );
        if( s.size() < kMinStem ) continue;
        bool metal = false, abbrev = false;
        if( roleWords().contains( s ) ) {
            metal  = isMetal( roleWords().value( s ).role );
            abbrev = roleWords().value( s ).abbrev;
        } else if( hatWords().contains( s ) ) {
            metal  = true;
            abbrev = abbrevHatWords().contains( s );
        } else if( !isTomWord( s ) ) {
            continue;
        }
        int v = 0;
        if( metal ) {
            if( c == QLatin1Char( 's' ) && abbrev ) v = -n;
            else if( c == QLatin1Char( 'l' ) ) v = n;
        } else {
            if( c == QLatin1Char( 'l' ) ) v = -n;
            else if( c == QLatin1Char( 'h' ) ) v = n;
        }
        if( v == 0 ) continue;
        *stem    = s;
        *variant = v;
        return true;
    }
    return false;
}

// THE SHORT FORM: a token of at least four letters that is the start of
// vocabulary words which all name ONE role (or one of the hat, tom or cymbal
// words) is that word, the shortest of them ("cowbe" cowbell, "shak" shaker,
// "snar" snare). A start shared with a modifier or with another role is no
// short form ("clos": closed hat and the modifier "closed").
QString shortFormOf( const QString &t )
{
    if( t.size() < 4 ) return QString();
    for( QChar c : t )
        if( !c.isLetter() ) return QString();
    static const QStringList all = [] {
        QStringList l;
        l << roleWords().keys() << QStringList( hatWords().values() ) << QStringLiteral( "tom" )
          << QStringLiteral( "cymbal" ) << QStringLiteral( "cym" ) << QStringLiteral( "bell" )
          << modifiers().keys() << velocityWords().keys() << QStringList( partnerWords().values() )
          << QStringLiteral( "v" ) << QStringLiteral( "vel" ) << QStringLiteral( "velo" )
          << QStringLiteral( "velocity" ) << QStringLiteral( "rr" ) << QStringLiteral( "alt" )
          << QStringLiteral( "var" ) << QStringLiteral( "loop" ) << QStringLiteral( "loops" );
        l.sort();
        return l;
    }();
    QString best;
    QString kind;   // what the matches name: one role, "hat", "tom", "cymbal" or "bell"
    for( const QString &w : all ) {
        if( w.size() <= t.size() || !w.startsWith( t ) ) continue;
        QString k;
        if( roleWords().contains( w ) ) k = roleName( roleWords().value( w ).role );
        else if( hatWords().contains( w ) ) k = QStringLiteral( "hat" );
        else if( isTomWord( w ) ) k = QStringLiteral( "tom" );
        else if( isCymbalWord( w ) ) k = QStringLiteral( "cymbal" );
        else if( isBellWord( w ) ) k = QStringLiteral( "bell" );
        else return QString();   // a modifier, a partner, a marker: no short form
        if( !kind.isEmpty() && k != kind ) return QString();
        kind = k;
        if( best.isEmpty() || w.size() < best.size() ) best = w;
    }
    return best;
}

// One word of a name as the planner reads it.
struct Lexed {
    QString word;              // the word read: the token, its stem or its full word
    QString spelling;          // the token as written
    int     variant   = 0;     // QBX-389: the glued suffix, -3..3 (0: none)
    bool    shortForm = false; // QBX-389: a short form, read as an abbreviation
};

Lexed lexOf( const QString &t )
{
    Lexed lx{ t, t };
    if( t.isEmpty() || isNumber( t ) || isExactVocabulary( t ) ) return lx;
    QString stem;
    int     v = 0;
    if( splitVariant( t, &stem, &v ) ) {
        lx.word    = stem;
        lx.variant = v;
        return lx;
    }
    if( isExactVocabulary( singular( t ) ) ) return lx;   // a plural, read as such
    const QString full = shortFormOf( t );
    if( !full.isEmpty() ) {
        lx.word      = full;
        lx.shortForm = true;
    }
    return lx;
}

// Is `w` a word this planner understands (the abbreviation rule ignores
// those)? A glued variant or a short form of one is understood too
// (QBX-389): "ohhl" beside "ohh" is the abbreviation's own variant, never a
// word it could stand for.
bool isVocabulary( const QString &w )
{
    if( isExactVocabulary( w ) || isExactVocabulary( singular( w ) ) ) return true;
    const Lexed lx = lexOf( w );
    return lx.variant != 0 || lx.shortForm;
}

// Split a path into its segments' words, the compounds joined (a variant
// glued to a compound's second word stays glued to the compound: "bass
// drumh" is "bassdrumh"), each word read by lexOf.
QList<Lexed> wordsOf( const QString &segment )
{
    const QStringList raw = tokens( segment );
    QStringList joined;
    for( int i = 0; i < raw.size(); ++i ) {
        if( i + 1 < raw.size() ) {
            const QString c = compoundOf( raw[i], raw[i + 1] );
            if( !c.isEmpty() ) {
                joined << c;
                ++i;
                continue;
            }
            // The second word with a glued variant: the compound plus that
            // variant, when the vocabulary reads it so.
            const QString &b = raw[i + 1];
            const QChar    e = b.isEmpty() ? QChar() : b.back();
            int run = 0;
            while( run < b.size() && b[b.size() - 1 - run] == e ) ++run;
            QString glued;
            for( int n = std::min( run, 3 ); n >= 1 && glued.isEmpty(); --n ) {
                const QString cc = compoundOf( raw[i], b.left( b.size() - n ) );
                if( !cc.isEmpty() && lexOf( cc + b.right( n ) ).variant != 0 ) glued = cc + b.right( n );
            }
            if( !glued.isEmpty() ) {
                joined << glued;
                ++i;
                continue;
            }
        }
        joined << raw[i];
    }
    QList<Lexed> out;
    for( const QString &w : joined ) out << lexOf( w );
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

// `key`: what the abbreviation rule looks for in the folder (the word as
// written, but a glued variant's stem: "ohh" of "ohhl", QBX-389).
void addRole( Reading &r, Role role, const QString &word, bool abbrev, const QString &key = QString() )
{
    if( !r.roles.contains( role ) ) r.roles << role;
    if( !r.by.contains( word ) ) r.by << word;
    if( !abbrev ) r.abbrevOnly = false;
    else if( r.abbrev.isEmpty() ) r.abbrev = key.isEmpty() ? word : key;
}

Reading read( const QList<Lexed> &words, const std::set<Mod> &extraMods )
{
    Reading r;
    std::set<Mod> mods = extraMods;
    bool hatWord = false, tomWord = false, cymbal = false, bell = false, hatAbbrev = false;
    QString hatSpelling, tomSpelling, hatKey;
    struct Hit {
        Word    word;
        QString spelling;   // for `by`
        QString key;        // for the abbreviation rule: the stem of a variant
    };
    QList<Hit> hits;
    for( const Lexed &lx : words ) {
        const QString &w0 = lx.word;
        const QString  w  = singular( w0 );
        if( modifiers().contains( w0 ) ) {
            mods.insert( modifiers().value( w0 ) );
            continue;
        }
        if( roleWords().contains( w ) ) {
            Word wd = roleWords().value( w );
            // A short form is an abbreviation, whatever word it is short for;
            // a variant's key is its stem ("ohh" of "ohhl").
            wd.abbrev = wd.abbrev || lx.shortForm;
            hits.append( { wd, lx.spelling, lx.shortForm ? lx.spelling : w0 } );
            continue;
        }
        if( hatWords().contains( w ) ) {
            hatWord     = true;
            hatSpelling = lx.spelling;
            hatKey      = lx.shortForm ? lx.spelling : w0;
            hatAbbrev   = abbrevHatWords().contains( w ) || lx.shortForm;
            continue;
        }
        if( isTomWord( w ) ) {
            tomWord     = true;
            tomSpelling = lx.spelling;
            continue;
        }
        if( isCymbalWord( w ) ) cymbal = true;
        if( isBellWord( w ) ) bell = true;
    }

    // Hats: an abbreviation names its own; a hat word takes its modifier.
    QList<Role> hats;
    for( const Hit &h : hits )
        if( ( h.word.role == Role::ClosedHat || h.word.role == Role::OpenHat ||
              h.word.role == Role::PedalHat ) && !hats.contains( h.word.role ) )
            hats << h.word.role;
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

    for( const Hit &h : hits ) addRole( r, h.word.role, h.spelling, h.word.abbrev, h.key );
    if( hatWord && !hats.isEmpty() && !r.roles.contains( hats.first() ) )
        addRole( r, hats.first(), hatSpelling, hatAbbrev, hatKey );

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

std::set<Mod> modsOf( const QList<Lexed> &words )
{
    std::set<Mod> m;
    for( const Lexed &w : words )
        if( modifiers().contains( w.word ) ) m.insert( modifiers().value( w.word ) );
    return m;
}

// The longer non-vocabulary word in the folder that `abbrev` may stand for.
QString collidingWord( const QString &abbrev, const FolderContext &ctx )
{
    // QBX-389: the abbreviation followed by nothing but one variant letter
    // ("chl" beside "ch") is its own variant, not a word it could stand for.
    auto ownVariant = [&]( const QString &t ) {
        const QString rest = t.mid( abbrev.size() );
        if( rest.isEmpty() || rest.size() > 3 ) return false;
        if( rest[0] != QLatin1Char( 'h' ) && rest[0] != QLatin1Char( 'l' ) && rest[0] != QLatin1Char( 's' ) )
            return false;
        for( QChar ch : rest )
            if( ch != rest[0] ) return false;
        return true;
    };
    QStringList hits;
    for( const QString &t : ctx.tokens )
        if( t.size() > abbrev.size() && t.startsWith( abbrev ) && !isNumber( t ) &&
            !isVocabulary( t ) && !ownVariant( t ) )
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
    // The toms: their place in a full five-tom kit. plan() PACKS the toms a
    // kit has onto 41 43 45 47 48 (QBX-381), so this is not where they land.
    case Role::TomFloor:   k = { 41, 43 }; break;
    case Role::TomLow:     k = { 43 }; break;
    case Role::Tom:        k = { 45 }; break;
    case Role::TomMid:     k = { 47 }; break;
    case Role::TomHigh:    k = { 48 }; break;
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
    const QList<Lexed> words = wordsOf( file );

    // Numbers, velocity tags and glued variants: the file name's alone.
    QStringList stemWords;
    for( int i = 0; i < words.size(); ++i ) {
        const QString &w = words[i].word;
        if( words[i].variant != 0 && c.variant == 0 ) c.variant = words[i].variant;
        if( isLoopWord( w ) ) c.loop = true;
        if( ( isVelocityMarker( w ) || isRoundRobinMarker( w ) ) && i + 1 < words.size() &&
            isNumber( words[i + 1].word ) ) {
            const int n = words[i + 1].word.toInt();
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
            // A PLAIN number names a different sound (QBX-381), not a
            // variant: it stays in the stem, so "Kick 1" and "Kick 2" are two
            // groups. The LAST one orders them; an earlier one is just a word.
            if( c.plain >= 0 ) stemWords << QString::number( c.plain );
            c.plain = w.toInt();
            continue;
        }
        stemWords << w;
    }
    for( const QString &s : segs )
        for( const QString &t : tokens( s ) )
            if( isLoopWord( t ) ) c.loop = true;
    // The base is the name without its variant (QBX-389: "Rack Tomh" and "Rack Tom"
    // share it), the stem tells the variants apart: each is its own sound.
    c.base = segs.join( QLatin1Char( '/' ) ) + QLatin1Char( '/' ) + stemWords.join( QLatin1Char( ' ' ) );
    c.stem = c.base;
    if( c.variant != 0 ) c.stem += QStringLiteral( " ~" ) + QString::number( c.variant );
    if( c.plain >= 0 ) c.stem += QStringLiteral( " #" ) + QString::number( c.plain );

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
    // Only a WORD makes a pair instrument's low one ("Bongo Low"). QBX-389
    // made a lower glued variant ("Bongol") the low one too, on the pair's
    // low key; QBX-391 (the author's decision of 2026-12-07, "only in pitch
    // order") retired that: the low key lies ABOVE the high one (bongo 61
    // over 60), so it is the pair's other standard key, and pass 1 gives it
    // only to a variant marked higher.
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

// THE TOMS (QBX-381): the primary toms are packed on the white keys F..C,
// lowest on 41.
const int kTomKeys[]  = { 41, 43, 45, 47, 48 };
const int kTomCount   = (int)( sizeof kTomKeys / sizeof kTomKeys[0] );
// Pass 2's "nearby": at most this many semitones from the role's standard
// keys (a tritone, half an octave either way).
const int kNearby     = 6;

bool isTom( Role r )
{
    return r == Role::TomFloor || r == Role::TomLow || r == Role::Tom || r == Role::TomMid ||
           r == Role::TomHigh;
}

// THE TOM KEYS ARE THE TOMS' (QBX-392, the author's decision of 2026-12-07):
// no other sound takes 41 43 45 47 48, even one the kit leaves empty. No
// other role has one as a standard key (roleKeys), so pass 1 never offers
// one; pass 2's search steps over them.
bool isTomKey( int k )
{
    for( int t : kTomKeys )
        if( t == k ) return true;
    return false;
}

// A tom's place in the packing, low to high: floor < high floor < low < tom <
// mid < high.
int tomRank( Role r, bool second )
{
    switch( r ) {
    case Role::TomFloor: return second ? 1 : 0;
    case Role::TomLow:   return 2;
    case Role::Tom:      return 3;
    case Role::TomMid:   return 4;
    case Role::TomHigh:  return 5;
    default:             return 6;
    }
}

struct Group {
    Role         role   = Role::None;
    bool         second = false;
    QString      stem;
    QList<Item>  items;
};

// The order of a role's glued variants after the plain one (QBX-389): the
// nearest to it first, the lower of two equally near (plain, l, h, ll, hh,
// ...; on a hat or cymbal plain, s, l, ...), so the plain one is the primary
// and the variants next to it in sound come next in keys.
int variantOrder( int v ) { return v == 0 ? 0 : 2 * std::abs( v ) - ( v < 0 ? 1 : 0 ); }

// The order of several sounds of one role: the name without its plain number
// and its variant, then the variant (variantOrder), then the number's VALUE
// (none first), then the path.
bool soundBefore( const Item &a, const Item &b )
{
    const int c = QString::compare( a.c.base, b.c.base, Qt::CaseInsensitive );
    if( c != 0 ) return c < 0;
    if( a.c.variant != b.c.variant ) return variantOrder( a.c.variant ) < variantOrder( b.c.variant );
    if( a.c.plain != b.c.plain ) return a.c.plain < b.c.plain;
    return pathCompare( a.in.relPath, b.in.relPath ) < 0;
}

// The toms' order, low to high: by their word; toms of one word by their
// plain number the drummer's way (Tom 1 the HIGHEST, an unnumbered one
// lowest); toms placed by their sound (all `tom`) after the named plain toms,
// by their measured pitch.
bool tomBefore( const Group &ga, const Group &gb )
{
    const Item &a = ga.items.first(), &b = gb.items.first();
    const int ra = tomRank( ga.role, ga.second ), rb = tomRank( gb.role, gb.second );
    if( ra != rb ) return ra < rb;
    if( a.byAudio != b.byAudio ) return !a.byAudio;
    if( a.byAudio && a.in.pitch != b.in.pitch ) return a.in.pitch < b.in.pitch;
    const int c = QString::compare( a.c.base, b.c.base, Qt::CaseInsensitive );
    if( c != 0 ) return c < 0;
    // QBX-389: a tom's glued variants in pitch order, lowest first
    // ("Rack Tomll" < "Rack Toml" < "Rack Tom" < ... < "Rack Tomhh").
    if( a.c.variant != b.c.variant ) return a.c.variant < b.c.variant;
    if( a.c.plain != b.c.plain ) {
        if( a.c.plain < 0 ) return true;
        if( b.c.plain < 0 ) return false;
        return a.c.plain > b.c.plain;
    }
    return pathCompare( a.in.relPath, b.in.relPath ) < 0;
}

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
            it.c.plain   = -1;
            it.c.variant = 0;
            it.c.stem    = QString( QChar( 1 ) ) + in.relPath;   // a group of its own: no name has a U+0001
            it.c.base    = stripExtension( in.relPath );
            ++p.byAudio;
        }
        items << it;
    }

    // Toms placed by their sound keep the role `tom`: the packing below sorts
    // them by their measured pitch (QBX-381; this was kTomLadder).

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

    // Groups in the order of their role's first key (the toms together, in
    // their packing order), then each role's sounds in their order.
    for( Group &g : groups )
        std::stable_sort( g.items.begin(), g.items.end(), []( const Item &a, const Item &b ) {
            if( a.c.velRank != b.c.velRank ) return a.c.velRank < b.c.velRank;
            if( a.c.number != b.c.number ) return a.c.number < b.c.number;
            return pathCompare( a.in.relPath, b.in.relPath ) < 0;
        } );
    std::stable_sort( groups.begin(), groups.end(), []( const Group &a, const Group &b ) {
        const bool ta = isTom( a.role ), tb = isTom( b.role );
        const int  ka = ta ? kTomKeys[0] : roleKeys( a.role, a.second ).value( 0 );
        const int  kb = tb ? kTomKeys[0] : roleKeys( b.role, b.second ).value( 0 );
        if( ka != kb ) return ka < kb;
        if( ta && tb ) return tomBefore( a, b );
        return soundBefore( a.items.first(), b.items.first() );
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

    // Each group in chunks of four layers, one zone each, keys to come.
    struct Pending {
        PlanZone zone;
        bool     second = false;
        int      chunk  = 0;      // 0: the group's first zone
        int      variant = 0;     // the group's glued variant (QBX-390's direction)
        QString  base;            // the group's name without its variant: its SERIES (QBX-391)
        bool     placed = false;
    };
    QList<Pending> zones;
    for( Group &g : groups ) {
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
            zones << Pending{ z, g.second, at / 4, g.items.first().c.variant, g.items.first().c.base };
        }
    }
    auto place = [&]( Pending &z, int key, bool overflow ) {
        z.zone.key      = key;
        z.zone.overflow = overflow;
        z.placed        = true;
        taken.insert( key );
    };

    // PASS 2's search (run once pass 1 is done): a leftover goes on a key the
    // kit leaves empty NEAR its role's standard keys (at most kNearby away;
    // the nearest, the lower of two equally near), kicks only downward from
    // 36, toms only upward from 48; -1 when none is free that near.
    //   QBX-390 (the author's decision of 2026-12-06): a leftover with a
    // glued VARIANT goes its own way from its role's first key (the plain
    // sound's). One
    // marked above the plain one (variant > 0: h, hh, ...; on a hat or cymbal
    // l, long) looks upward first, one marked below (variant < 0: l, ll, ...;
    // on a hat or cymbal s, short) downward first, the nearest free key that
    // way within kNearby; only when that way has none, the other way, then
    // (-1) the top. Leftovers are taken nearest-to-plain first (variantOrder),
    // each going outward, so a series lll .. hh lands in ascending keys. A
    // kick's variant follows it too (a plain-numbered kick keeps going down);
    // the toms keep their packing and go upward.
    //   QBX-391: its own way starts BEYOND the key of its series' variants
    // nearer to plain on its side (same role, same name without the variant),
    // still within kNearby of the role's first key. Pass 1 may have put h on
    // a further standard key (the snare's 40) and left a gap (39) that hh,
    // going up from 38, would fill below h.
    //   QBX-392: a non-tom leftover never takes a tom key (isTomKey), empty
    // or not. Every search below steps over one and goes on the same way,
    // still within kNearby; the other way and the top follow as before.
    auto nearFree = [&]( const Pending &z ) -> int {
        const Role role = z.zone.role;
        const bool second = z.second;
        const int  variant = z.variant;
        if( variant != 0 && !isTom( role ) ) {
            const int anchor = roleKeys( role, second ).value( 0, -1 );
            if( anchor < 0 ) return -1;
            const int way = variant > 0 ? 1 : -1;
            int from = anchor;
            for( const Pending &o : zones )
                if( o.placed && o.zone.role == role && o.second == second && o.base == z.base &&
                    o.variant * way > 0 && std::abs( o.variant ) < std::abs( variant ) &&
                    ( o.zone.key - from ) * way > 0 )
                    from = o.zone.key;
            for( int k = from + way; std::abs( k - anchor ) <= kNearby && k >= 0 && k <= 127; k += way )
                if( !taken.contains( k ) && !isTomKey( k ) ) return k;
            for( int d = 1; d <= kNearby; ++d ) {
                const int k = anchor - way * d;
                if( k < 0 || k > 127 ) break;
                if( !taken.contains( k ) && !isTomKey( k ) ) return k;
            }
            return -1;
        }
        if( role == Role::Kick ) {
            for( int d = 1; d <= kNearby; ++d )
                if( 36 - d >= 0 && !taken.contains( 36 - d ) ) return 36 - d;
            return -1;
        }
        if( isTom( role ) ) {
            const int top = kTomKeys[kTomCount - 1];
            for( int d = 1; d <= kNearby; ++d )
                if( top + d <= 127 && !taken.contains( top + d ) ) return top + d;
            return -1;
        }
        const QVector<int> homes = roleKeys( role, second );
        if( homes.isEmpty() ) return -1;
        const auto [lo, hi] = std::minmax_element( homes.begin(), homes.end() );
        for( int d = 1; d <= kNearby; ++d )
            for( int k = std::max( 0, *lo - d ); k <= std::min( 127, *hi + d ); ++k ) {
                if( taken.contains( k ) || isTomKey( k ) ) continue;
                int dist = 128;
                for( int h : homes ) dist = std::min( dist, std::abs( k - h ) );
                if( dist == d ) return k;
            }
        return -1;
    };

    // PASS 1 (QBX-381): every sound on its role's standard key.
    //   The toms, packed low to high on 41 43 45 47 48; a further zone of a
    //   tom (more than four layers) is the next tom up, marked overflow.
    int slot = 0;
    for( Pending &z : zones )
        if( isTom( z.zone.role ) && slot < kTomCount ) place( z, kTomKeys[slot++], z.chunk > 0 );
    //   Every other role's first sound on its first key ...
    for( Pending &z : zones ) {
        if( isTom( z.zone.role ) || z.chunk > 0 ) continue;
        const int k = roleKeys( z.zone.role, z.second ).value( 0, -1 );
        if( k >= 0 && !taken.contains( k ) ) place( z, k, false );
    }
    //   ... then its next sounds on its other standard keys (a second kick
    //   on 35, a second snare on 40), first zones before further ones.
    //   IN PITCH ORDER (QBX-391, the author's decision of 2026-12-07): a
    //   sound with a glued variant takes another standard key only when its
    //   mark lies on that key's side of the role's first key, the plain
    //   sound's (the reference even when no plain sound holds it): a key
    //   above to h, hh, ... (a hat's or cymbal's l, long), a key below to
    //   l, ll, ... (s, short). Zones come nearest-to-plain first, so the
    //   nearest eligible variant takes it; a key no eligible variant takes
    //   stays free for the next sounds and for pass 2. The other key of a
    //   low/high pair is such a key (the low bongo's 61 lies above 60, so
    //   Bongoh takes it, never Bongol). An unmarked sound (a plain number, a
    //   name without a variant) takes the next free one, as before.
    for( int further = 0; further < 2; ++further )
        for( Pending &z : zones ) {
            if( z.placed || isTom( z.zone.role ) || ( z.chunk > 0 ) != ( further == 1 ) ) continue;
            const QVector<int> keys = roleKeys( z.zone.role, z.second );
            for( int i = 0; i < keys.size(); ++i )
                if( !taken.contains( keys[i] ) ) {
                    if( i > 0 && z.variant != 0 && ( keys[i] - keys[0] ) * z.variant < 0 ) continue;
                    place( z, keys[i], i > 0 );
                    break;
                }
        }

    // PASS 2: each leftover, in order, near its role's keys; else "on top",
    // the free keys from 82 (then 34 down).
    QList<int> onTop;
    for( int i = 0; i < zones.size(); ++i ) {
        Pending &z = zones[i];
        if( z.placed ) continue;
        const int k = nearFree( z );
        if( k >= 0 ) place( z, k, true );
        else onTop << i;
    }
    QStringList noKeyLines;
    for( int i : onTop ) {
        Pending &z = zones[i];
        const int k = nextFree();
        if( k < 0 ) {
            for( const PlanLayer &l : z.zone.layers ) {
                ++p.noKey;
                noKeyLines << QStringLiteral( "key=-|role=%1|file=%2|no-free-key" )
                                  .arg( roleName( z.zone.role ), l.relPath );
            }
            continue;
        }
        place( z, k, true );
    }
    for( const Pending &z : zones )
        if( z.placed ) p.zones << z.zone;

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
