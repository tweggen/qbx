#include "app/testkit/sexternmediatestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/shell/sselfcontained.h"
#include "app/model/srecordingfiles.h"
#include "app/model/sexternfile.h"
#include "app/model/sproject.h"

#include <QDebug>
#include <QDomElement>
#include <QStringList>

// --- assert-extern-files ----------------------------------------------------

SApplyResult SAssertExternFilesAction::apply( SProject *project )
{
    if( !project ) {
        qWarning() << "assert-extern-files FAILED: no project";
        return { false, nullptr };
    }

    const QHash<QString,SExternFile*> &files = project->externFiles();
    int missing = 0;
    QStringList missingPaths;
    for( auto it = files.constBegin(); it != files.constEnd(); ++it ) {
        if( it.value() && it.value()->isMissing() ) {
            ++missing;
            missingPaths << it.key();
        }
    }
    const QStringList external = project->externalMediaPaths();

    bool ok = true;
    if( count_ >= 0 && files.size() != count_ ) {
        qWarning() << "assert-extern-files FAILED: count is" << files.size()
                   << "expected" << count_;
        ok = false;
    }
    if( missing_ >= 0 && missing != missing_ ) {
        qWarning() << "assert-extern-files FAILED: missing is" << missing
                   << "expected" << missing_ << "—" << missingPaths;
        ok = false;
    }
    if( external_ >= 0 && external.size() != external_ ) {
        qWarning() << "assert-extern-files FAILED: external is" << external.size()
                   << "expected" << external_ << "—" << external;
        ok = false;
    }
    if( !ok ) return { false, nullptr };

    qDebug() << "assert-extern-files: OK — count" << files.size()
             << "missing" << missing << "external" << external.size();
    return { true, nullptr };   // assertions are not undoable
}

SApplyResult SAssertUnusedRecordingsAction::apply( SProject *project )
{
    if( !project ) {
        qWarning() << "assert-unused-recordings FAILED: no project";
        return { false, nullptr };
    }
    const QList<srecfiles::Orphan> list = srecfiles::scanUnused( project );

    QStringList report;
    for( const srecfiles::Orphan &o : list )
        report << QStringLiteral( "%1 (%2)" ).arg( o.path ).arg( o.why );
    const QString joined = report.join( QStringLiteral( "; " ) );

    bool ok = true;
    if( count_ >= 0 && list.size() != count_ ) {
        qWarning() << "assert-unused-recordings FAILED: count is"
                   << list.size() << "expected" << count_ << "—" << joined;
        ok = false;
    }
    if( !contains_.isEmpty() && !joined.contains( contains_ ) ) {
        qWarning() << "assert-unused-recordings FAILED: no entry contains"
                   << contains_ << "—" << joined;
        ok = false;
    }
    if( !absent_.isEmpty() && joined.contains( absent_ ) ) {
        qWarning() << "assert-unused-recordings FAILED: an entry contains"
                   << absent_ << "which must be absent —" << joined;
        ok = false;
    }
    if( ok )
        qDebug() << "assert-unused-recordings: OK —" << list.size()
                 << "entry(ies):" << joined;
    return { ok, nullptr };
}

void SAssertUnusedRecordingsAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "count", count_ );
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
}

bool SAssertUnusedRecordingsAction::readXml( const QDomElement &elem, int )
{
    count_    = elem.attribute( "count", "-1" ).toInt();
    contains_ = elem.attribute( "contains", "" );
    absent_   = elem.attribute( "absent", "" );
    return true;
}

static const bool s_reg_assert_unused_recordings = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-unused-recordings" ),
        []{ return new SAssertUnusedRecordingsAction; } ), true );

void SAssertExternFilesAction::writeXml( QDomElement &elem ) const
{
    if( count_    >= 0 ) elem.setAttribute( "count",    count_ );
    if( missing_  >= 0 ) elem.setAttribute( "missing",  missing_ );
    if( external_ >= 0 ) elem.setAttribute( "external", external_ );
}

bool SAssertExternFilesAction::readXml( const QDomElement &elem, int /*version*/ )
{
    count_    = elem.attribute( "count",    "-1" ).toInt();
    missing_  = elem.attribute( "missing",  "-1" ).toInt();
    external_ = elem.attribute( "external", "-1" ).toInt();
    if( count_ < 0 && missing_ < 0 && external_ < 0 ) {
        qWarning() << "assert-extern-files::readXml: nothing to assert";
        return false;
    }
    return true;
}

static const bool s_reg_assert_extern_files = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-extern-files" ),
        []{ return new SAssertExternFilesAction; }
    ), true
);

// --- collect-external-media -------------------------------------------------

SApplyResult SCollectExternalMediaAction::apply( SProject *project )
{
    if( !project ) {
        qWarning() << "collect-external-media FAILED: no project";
        return { false, nullptr };
    }

    // THE PRODUCTION PASS (plan 59 V3, QBX-360): make-self-contained, the
    // verb the resources dock's button submits.
    SMakeSelfContainedAction pass;
    const SApplyResult res = pass.apply( project );
    const sselfcontained::Report &r = SMakeSelfContainedAction::lastReport();
    const int copied = r.copied;
    const QStringList &skippedMissing = r.missing;
    const QStringList &failed = r.failed;

    bool ok = res.applied;
    if( expectCopied_ >= 0 && copied != expectCopied_ ) {
        qWarning() << "collect-external-media FAILED: copied" << copied
                   << "expected" << expectCopied_;
        ok = false;
    }
    if( expectMissing_ >= 0 && skippedMissing.size() != expectMissing_ ) {
        qWarning() << "collect-external-media FAILED: skipped-missing"
                   << skippedMissing.size() << "expected" << expectMissing_
                   << "—" << skippedMissing;
        ok = false;
    }
    if( expectFailed_ >= 0 && failed.size() != expectFailed_ ) {
        qWarning() << "collect-external-media FAILED: failed" << failed.size()
                   << "expected" << expectFailed_ << "—" << failed;
        ok = false;
    }
    if( !ok ) {
        if( res.inverse ) {   // put the references back: a failed step changes nothing
            delete res.inverse->apply( project ).inverse;
            delete res.inverse;
        }
        return { false, nullptr };
    }

    qDebug() << "collect-external-media: OK — copied" << copied
             << "missing" << skippedMissing.size()
             << "failed" << failed.size();
    // UNDOABLE since plan 59 V3: the references move back; the copies stay.
    return { true, res.inverse };
}

void SCollectExternalMediaAction::writeXml( QDomElement &elem ) const
{
    if( expectCopied_  >= 0 ) elem.setAttribute( "expectCopied",  expectCopied_ );
    if( expectMissing_ >= 0 ) elem.setAttribute( "expectMissing", expectMissing_ );
    if( expectFailed_  >= 0 ) elem.setAttribute( "expectFailed",  expectFailed_ );
}

bool SCollectExternalMediaAction::readXml( const QDomElement &elem, int /*version*/ )
{
    expectCopied_  = elem.attribute( "expectCopied",  "-1" ).toInt();
    expectMissing_ = elem.attribute( "expectMissing", "-1" ).toInt();
    expectFailed_  = elem.attribute( "expectFailed",  "-1" ).toInt();
    return true;
}

static const bool s_reg_collect_external_media = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "collect-external-media" ),
        []{ return new SCollectExternalMediaAction; }
    ), true
);
