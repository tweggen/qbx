#include "app/objects/sampler/ssamplerexchange.h"

#include "app/actions/sactionregistry.h"
#include "app/objects/sampler/ssamplerlibraryactions.h"
#include "app/objects/sampler/ssamplerprogram.h"

#include "tw/sampler/twsamplerprogrammodel.h"

#include <QDebug>
#include <QDomElement>
#include <QStringList>

#include <algorithm>
#include <string>

using audio::twSamplerEdit;
using audio::twSamplerPrior;
using audio::twSamplerProgramModel;
using audio::twSamplerScope;

namespace {

// A zone's integer parameter as the core writes it (the C locale's digits).
int zoneInt( const twSamplerProgramModel &m, std::uint32_t id, const char *attr )
{
    std::string s;
    if( !m.value( twSamplerScope::Zone, id, attr, &s ) ) return 0;
    return QString::fromStdString( s ).toInt();
}

QVector<std::uint32_t> covering( const twSamplerProgramModel &m, int key )
{
    QVector<std::uint32_t> out;
    for( std::uint32_t id : m.zonesCoveringKey( key ) ) out.append( id );
    return out;
}

bool sameSet( QVector<std::uint32_t> a, QVector<std::uint32_t> b )
{
    std::sort( a.begin(), a.end() );
    std::sort( b.begin(), b.end() );
    return a == b;
}

struct Span {
    int lo = 127, hi = 0;
};

Span spanOf( const twSamplerProgramModel &m, const QVector<std::uint32_t> &ids )
{
    Span s;
    for( std::uint32_t id : ids ) {
        s.lo = std::min( s.lo, zoneInt( m, id, "keyLo" ) );
        s.hi = std::max( s.hi, zoneInt( m, id, "keyHi" ) );
    }
    return s;
}

void addMoves( const twSamplerProgramModel &m, const QVector<std::uint32_t> &ids, int d,
               std::vector<ssamplerexchange::Move> &out )
{
    for( std::uint32_t id : ids ) {
        ssamplerexchange::Move mv;
        mv.zone    = id;
        mv.keyLo   = zoneInt( m, id, "keyLo" );
        mv.keyHi   = zoneInt( m, id, "keyHi" );
        mv.rootKey = zoneInt( m, id, "rootKey" );
        mv.toLo    = mv.keyLo + d;
        mv.toHi    = mv.keyHi + d;
        mv.toRoot  = mv.rootKey + d;
        out.push_back( mv );
    }
}

bool inMidi( int k ) { return k >= 0 && k <= 127; }

}  // namespace

QString ssamplerexchange::idText( const QVector<std::uint32_t> &ids )
{
    QStringList parts;
    for( std::uint32_t id : ids ) parts << QString::number( id );
    return parts.join( QLatin1Char( ';' ) );
}

ssamplerexchange::Plan ssamplerexchange::plan( const twSamplerProgramModel &m, int fromKey, int toKey )
{
    Plan p;
    for( int k : { fromKey, toKey } )
        if( !inMidi( k ) ) {
            p.why = QStringLiteral( "key %1 is not a MIDI key (0..127)" ).arg( k );
            return p;
        }
    if( fromKey == toKey ) {
        p.why = QStringLiteral( "fromKey and toKey are the same key (%1): nothing moves" ).arg( fromKey );
        return p;
    }
    p.from = covering( m, fromKey );
    p.to   = covering( m, toKey );
    if( p.from.isEmpty() ) {
        p.why = QStringLiteral( "no zone covers key %1: there is no sound to move" ).arg( fromKey );
        return p;
    }

    QVector<std::uint32_t> shared;
    for( std::uint32_t id : p.from )
        if( p.to.contains( id ) ) shared.append( id );

    if( p.to.isEmpty() || sameSet( p.from, p.to ) ) {
        // A MOVE: to an empty key, or a sound dragged by one of its own keys.
        addMoves( m, p.from, toKey - fromKey, p.moves );
    } else if( !shared.isEmpty() ) {
        p.why = QStringLiteral( "key %1 (zones %2) and key %3 (zones %4) share zone(s) %5 but not "
                                "every zone: which sound moves is ambiguous" )
                    .arg( fromKey ).arg( idText( p.from ) ).arg( toKey ).arg( idText( p.to ) )
                    .arg( idText( shared ) );
        return p;
    } else {
        // AN EXCHANGE: the two sounds swap their key spans.
        const Span a = spanOf( m, p.from );
        const Span b = spanOf( m, p.to );
        const int wa = a.hi - a.lo + 1;
        const int wb = b.hi - b.lo + 1;
        if( wa != wb ) {
            p.why = QStringLiteral( "the sound on key %1 spans %2 key(s) (%3..%4) and the sound on key %5 "
                                    "spans %6 (%7..%8): an exchange needs the same number of keys" )
                        .arg( fromKey ).arg( wa ).arg( a.lo ).arg( a.hi )
                        .arg( toKey ).arg( wb ).arg( b.lo ).arg( b.hi );
            return p;
        }
        const int d = b.lo - a.lo;
        if( d == 0 ) {
            p.why = QStringLiteral( "the sounds on key %1 and key %2 span the same keys: nothing moves" )
                        .arg( fromKey ).arg( toKey );
            return p;
        }
        p.exchange = true;
        addMoves( m, p.from, d, p.moves );
        addMoves( m, p.to, -d, p.moves );
    }

    // Every moved zone stays a MIDI zone, root included.
    for( const Move &mv : p.moves )
        if( !inMidi( mv.toLo ) || !inMidi( mv.toHi ) || !inMidi( mv.toRoot ) ) {
            p.why = QStringLiteral( "zone %1 would move to keys %2..%3 (root %4), outside 0..127" )
                        .arg( mv.zone ).arg( mv.toLo ).arg( mv.toHi ).arg( mv.toRoot );
            return p;
        }
    // ...and lands on no key a zone that stays covers (at any velocity).
    for( const Move &mv : p.moves ) {
        if( mv.toLo > mv.toHi ) continue;   // an inverted zone covers no key
        for( std::uint32_t other : m.zoneIds() ) {
            bool moving = false;
            for( const Move &o : p.moves )
                if( o.zone == other ) moving = true;
            if( moving ) continue;
            const int lo = zoneInt( m, other, "keyLo" );
            const int hi = zoneInt( m, other, "keyHi" );
            if( lo > hi ) continue;
            if( mv.toLo <= hi && lo <= mv.toHi ) {
                p.why = QStringLiteral( "zone %1 on keys %2..%3 would overlap zone %4 (keys %5..%6)" )
                            .arg( mv.zone ).arg( mv.toLo ).arg( mv.toHi ).arg( other ).arg( lo ).arg( hi );
                return p;
            }
        }
    }
    p.ok = true;
    return p;
}

// ==================================================== exchange-zone-keys ===

SApplyResult SExchangeZoneKeysAction::apply( SProject *project )
{
    QString why;
    if( !hasFrom_ || !hasTo_ ) return refuse( QStringLiteral( "exchange-zone-keys needs fromKey= and toKey=" ) );
    SSamplerProgram *prog = program( project, false, &why );
    if( !prog ) return refuse( why );
    if( !prog->isReadable() )
        return refuse( QStringLiteral( "the program could not be read on load; it is kept as it was and "
                                       "cannot be edited" ) );
    const ssamplerexchange::Plan p = ssamplerexchange::plan( prog->model(), fromKey_, toKey_ );
    if( !p.ok ) return refuse( p.why );

    auto editsOf = []( const ssamplerexchange::Move &mv ) {
        std::vector<twSamplerEdit> e( 3 );
        e[0].attr = "keyLo";   e[0].value = std::to_string( mv.toLo );
        e[1].attr = "keyHi";   e[1].value = std::to_string( mv.toHi );
        e[2].attr = "rootKey"; e[2].value = std::to_string( mv.toRoot );
        return e;
    };
    const QString what =
        p.exchange
            ? QStringLiteral( "exchanged key %1 (zones %2) and key %3 (zones %4)" )
                  .arg( fromKey_ ).arg( ssamplerexchange::idText( p.from ) ).arg( toKey_ )
                  .arg( ssamplerexchange::idText( p.to ) )
            : QStringLiteral( "moved key %1 (zones %2) to key %3" )
                  .arg( fromKey_ ).arg( ssamplerexchange::idText( p.from ) ).arg( toKey_ );

    // A LIBRARY INSTANCE (invariant 35): one overlay set-zone per moved zone,
    // each attribute with its `.was`; the base is never written. The inverse
    // is the instance's whole state before, so one undo removes every verb.
    if( prog->isLibrary() ) {
        const SSamplerProgram::ProgramState before = prog->programState();
        std::string err;
        if( !prog->editLibrary(
                [&]( audio::twSamplerLibrary &lib ) {
                    for( const ssamplerexchange::Move &mv : p.moves )
                        if( !lib.recordSet( twSamplerScope::Zone, false, { mv.zone }, editsOf( mv ), &err ) )
                            return false;
                    return true;
                },
                &why ) )
            return refuse( err.empty() ? why : QString::fromStdString( err ) );
        qInfo().noquote() << QStringLiteral( "exchange-zone-keys: track %1 slot %2: %3, %4 zone(s) moved, "
                                             "an overlay edit on the library" )
                                 .arg( trackPath_ ).arg( slotIndex_ ).arg( what ).arg( p.moves.size() );
        return { true, new SRestoreSamplerStateAction( trackPath_, slotIndex_, before.library, before.program,
                                                       before.base, before.overlay ) };
    }

    // A PROGRAM OF ITS OWN: the core's set-zone per moved zone, on edit()'s
    // copy (all or nothing); the inverse writes back every replaced value.
    std::vector<twSamplerPrior> prior;
    std::string err;
    if( !prog->edit(
            [&]( twSamplerProgramModel &m ) {
                for( const ssamplerexchange::Move &mv : p.moves ) {
                    std::vector<twSamplerPrior> one;
                    if( !m.set( twSamplerScope::Zone, false, { mv.zone }, editsOf( mv ), &one, &err ) )
                        return false;
                    prior.insert( prior.end(), one.begin(), one.end() );
                }
                return true;
            },
            &why ) )
        return refuse( why.isEmpty() ? QString::fromStdString( err ) : why );
    qInfo().noquote() << QStringLiteral( "exchange-zone-keys: track %1 slot %2: %3, %4 zone(s) moved" )
                             .arg( trackPath_ ).arg( slotIndex_ ).arg( what ).arg( p.moves.size() );
    QList<SRestoreSamplerValuesAction::Prior> inv;
    for( const twSamplerPrior &pr : prior )
        inv.append( { pr.id, QString::fromStdString( pr.attr ), QString::fromStdString( pr.value ) } );
    return { true, new SRestoreSamplerValuesAction( trackPath_, slotIndex_, QStringLiteral( "zone" ), inv ) };
}

void SExchangeZoneKeysAction::writeXml( QDomElement &elem ) const
{
    writeAddress( elem );
    if( hasFrom_ ) elem.setAttribute( "fromKey", fromKey_ );
    if( hasTo_ ) elem.setAttribute( "toKey", toKey_ );
}

bool SExchangeZoneKeysAction::readXml( const QDomElement &elem, int /*version*/ )
{
    readAddress( elem );
    bool ok = true;
    hasFrom_ = elem.hasAttribute( "fromKey" );
    fromKey_ = hasFrom_ ? elem.attribute( "fromKey" ).toInt( &ok ) : -1;
    if( !ok ) fromKey_ = 1 << 20;   // not a number: refused as not a MIDI key
    ok     = true;
    hasTo_ = elem.hasAttribute( "toKey" );
    toKey_ = hasTo_ ? elem.attribute( "toKey" ).toInt( &ok ) : -1;
    if( !ok ) toKey_ = 1 << 20;
    return true;
}

QStringList SExchangeZoneKeysAction::knownAttributes() const
{
    return addressAttributes() << QStringLiteral( "fromKey" ) << QStringLiteral( "toKey" );
}

static const bool s_reg_sampler_exchange = [] {
    SActionRegistry::instance().registerType( QStringLiteral( "exchange-zone-keys" ),
                                              [] { return new SExchangeZoneKeysAction; } );
    return true;
}();
