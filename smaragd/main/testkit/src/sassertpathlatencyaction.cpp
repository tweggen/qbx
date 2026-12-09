#include "app/testkit/sassertpathlatencyaction.h"

#include <QDebug>
#include <QDomElement>

#include "app/actions/sactionregistry.h"
#include "app/model/splacements.h"
#include "app/objects/track/strack.h"

SApplyResult SAssertPathLatencyAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };

    // Proposal 60 M1: `path` and `align` do not exist in the graph yet. A case
    // that asks for them must fail, not pass on an attribute nobody read.
    if( !path_.isEmpty() || !align_.isEmpty() ) {
        qWarning().noquote() << "assert-path-latency FAILED: path/align are not answered "
                                "before proposal 60 M4; M1 answers own only";
        return { false, nullptr };
    }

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
}

bool SAssertPathLatencyAction::readXml( const QDomElement &elem, int )
{
    trackPath_ = elem.attribute( "trackPath" );
    slot_      = elem.attribute( "slot", "-1" ).toInt();
    own_       = elem.attribute( "own" );
    path_      = elem.attribute( "path" );
    align_     = elem.attribute( "align" );
    return !trackPath_.isEmpty();
}

static const bool s_reg_assert_path_latency = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-path-latency" ),
        []{ return new SAssertPathLatencyAction; } ), true );
