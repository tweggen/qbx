#include "app/testkit/sassertpathlatencyaction.h"

#include <QDebug>
#include <QDomElement>

#include "app/actions/sactionregistry.h"
#include "app/model/splacements.h"
#include "app/objects/track/strack.h"

SApplyResult SAssertPathLatencyAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };

    // Proposal 60 M4: path and align are PUBLISHED values. Publish first,
    // through the product's own entry (SProject::publishLatency(), the walk
    // the render session also runs), so the seam reads what the next render
    // would read -- and a case need not depend on the event loop having run
    // the coalesced publish after its last edit.
    project->publishLatency();

    QString root;
    STrack *t = dynamic_cast<STrack *>( splacements::laneBySpec( project, trackPath_, root ) );
    if( !t ) {
        qWarning().noquote() << "assert-path-latency FAILED: no track at" << trackPath_;
        return { false, nullptr };
    }
    const QString desc = t->describePathLatency( slot_ );
    if( desc.isEmpty() ) {
        qWarning().noquote() << "assert-path-latency FAILED [" << trackPath_ << "slot" << slot_
                             << "]: no such slot, or no chain";
        return { false, nullptr };
    }

    bool ok = true;
    if( !own_.isEmpty() ) {
        const QString want = QStringLiteral( "own=%1" ).arg( own_ );
        // Exact: the field is the whole token up to the next separator.
        const QString got = desc.section( '|', 0, 0 );
        if( got != want ) {
            qWarning().noquote() << "assert-path-latency FAILED [" << trackPath_ << "slot"
                                 << slot_ << "] own: got" << got << "want" << want;
            ok = false;
        }
    }
    // Each further field is an exact token, matched wherever it sits, so a
    // field appended later cannot break a case that asks for this one.
    auto field = [&desc]( const QString &key ) -> QString {
        for( const QString &tok : desc.split( '|' ) )
            if( tok.startsWith( key + QLatin1Char( '=' ) ) ) return tok;
        return QString();
    };
    auto check = [&]( const QString &key, const QString &want ) {
        if( want.isEmpty() ) return;
        const QString got = field( key );
        if( got.isEmpty() ) {
            qWarning().noquote() << "assert-path-latency FAILED [" << trackPath_ << "slot"
                                 << slot_ << "]: no" << key << "field in" << desc;
            ok = false;
            return;
        }
        if( got != key + QLatin1Char( '=' ) + want ) {
            qWarning().noquote() << "assert-path-latency FAILED [" << trackPath_ << "slot"
                                 << slot_ << "]" << key << ": got" << got << "want"
                                 << ( key + QLatin1Char( '=' ) + want );
            ok = false;
        }
    };
    check( QStringLiteral( "path" ), path_ );
    check( QStringLiteral( "align" ), align_ );
    check( QStringLiteral( "lin" ), lin_ );
    check( QStringLiteral( "mainAlign" ), mainAlign_ );
    check( QStringLiteral( "keyAlign" ), keyAlign_ );
    check( QStringLiteral( "faderLin" ), faderLin_ );

    if( ok )
        qInfo().noquote() << "assert-path-latency OK [" << trackPath_ << "slot" << slot_
                          << "]" << desc;
    return { ok, nullptr };
}

void SAssertPathLatencyAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    if( slot_ >= 0 )         elem.setAttribute( "slot", slot_ );
    if( !own_.isEmpty() )    elem.setAttribute( "own", own_ );
    if( !path_.isEmpty() )   elem.setAttribute( "path", path_ );
    if( !align_.isEmpty() )  elem.setAttribute( "align", align_ );
    if( !lin_.isEmpty() )    elem.setAttribute( "lin", lin_ );
    if( !mainAlign_.isEmpty() ) elem.setAttribute( "mainAlign", mainAlign_ );
    if( !keyAlign_.isEmpty() )  elem.setAttribute( "keyAlign", keyAlign_ );
    if( !faderLin_.isEmpty() )  elem.setAttribute( "faderLin", faderLin_ );
}

bool SAssertPathLatencyAction::readXml( const QDomElement &elem, int )
{
    trackPath_ = elem.attribute( "trackPath" );
    slot_      = elem.attribute( "slot", "-1" ).toInt();
    own_       = elem.attribute( "own" );
    path_      = elem.attribute( "path" );
    align_     = elem.attribute( "align" );
    lin_       = elem.attribute( "lin" );
    mainAlign_ = elem.attribute( "mainAlign" );
    keyAlign_  = elem.attribute( "keyAlign" );
    faderLin_  = elem.attribute( "faderLin" );
    return !trackPath_.isEmpty();
}

static const bool s_reg_assert_path_latency = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-path-latency" ),
        []{ return new SAssertPathLatencyAction; } ), true );
