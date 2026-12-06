#include "app/testkit/sexternmediatestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/shell/sselfcontained.h"
#include "app/model/srecordingfiles.h"
#include "app/model/sexternfile.h"
#include "app/model/sproject.h"
#include "app/model/sunusedfiles.h"
#include "app/shell/smainwindow.h"

#include <QApplication>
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

// --- assert-unused-files (QBX-374) ---------------------------------------

namespace {

SMainWindow *unusedFilesWindow()
{
    // NOT QApplication::activeWindow(): a --test-case run never shows the
    // window, so nothing is ever "active" under QT_QPA_PLATFORM=offscreen.
    for( QWidget *w : QApplication::topLevelWidgets() )
        if( SMainWindow *win = qobject_cast<SMainWindow *>( w ) ) return win;
    return nullptr;
}

int unusedField( const QString &desc, const QString &key )
{
    for( const QString &part : desc.split( QLatin1Char( '|' ) ) )
        if( part.startsWith( key + QLatin1Char( '=' ) ) ) {
            bool ok = false;
            const int n = part.mid( key.size() + 1 ).toInt( &ok );
            return ok ? n : -1;
        }
    return -1;
}

}  // namespace

SApplyResult SAssertUnusedFilesAction::apply( SProject *project )
{
    QString desc;
    if( dock_ ) {
        SMainWindow *win = unusedFilesWindow();
        if( !win ) {
            qWarning() << "assert-unused-files FAILED: no main window";
            return { false, nullptr };
        }
        desc = win->describeUnusedFilesDock();
    } else {
        if( !project ) {
            qWarning() << "assert-unused-files FAILED: no project";
            return { false, nullptr };
        }
        desc = sunusedfiles::describe( project );
    }

    bool ok = true;
    if( recordings_ >= 0 && unusedField( desc, QStringLiteral( "recordings" ) ) != recordings_ ) {
        qWarning().noquote() << "assert-unused-files FAILED: recordings is"
                             << unusedField( desc, QStringLiteral( "recordings" ) )
                             << "expected" << recordings_ << "—" << desc;
        ok = false;
    }
    if( media_ >= 0 && unusedField( desc, QStringLiteral( "media" ) ) != media_ ) {
        qWarning().noquote() << "assert-unused-files FAILED: media is"
                             << unusedField( desc, QStringLiteral( "media" ) )
                             << "expected" << media_ << "—" << desc;
        ok = false;
    }
    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
        qWarning().noquote() << "assert-unused-files FAILED: expected" << contains_
                             << "in" << desc;
        ok = false;
    }
    if( !absent_.isEmpty() && desc.contains( absent_ ) ) {
        qWarning().noquote() << "assert-unused-files FAILED: did not expect" << absent_
                             << "in" << desc;
        ok = false;
    }
    if( ok ) qDebug().noquote() << "assert-unused-files: OK —" << desc;
    return { ok, nullptr };   // assertions are not undoable
}

void SAssertUnusedFilesAction::writeXml( QDomElement &elem ) const
{
    if( recordings_ >= 0 ) elem.setAttribute( "recordings", recordings_ );
    if( media_ >= 0 )      elem.setAttribute( "media", media_ );
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
    if( dock_ ) elem.setAttribute( "dock", "1" );
}

bool SAssertUnusedFilesAction::readXml( const QDomElement &elem, int )
{
    recordings_ = elem.attribute( "recordings", "-1" ).toInt();
    media_      = elem.attribute( "media", "-1" ).toInt();
    contains_   = elem.attribute( "contains", "" );
    absent_     = elem.attribute( "absent", "" );
    dock_       = elem.attribute( "dock", "0" ) == QLatin1String( "1" );
    return true;
}

static const bool s_reg_assert_unused_files = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-unused-files" ),
        []{ return new SAssertUnusedFilesAction; } ), true );

// --- assert-file-list (QBX-377) ------------------------------------------

namespace {
// The `scans=` the previous assert-file-list read, for scansSinceLast.
int s_lastFileListScans = -1;
}

SApplyResult SAssertFileListAction::apply( SProject * )
{
    SMainWindow *win = unusedFilesWindow();
    if( !win ) {
        qWarning() << "assert-file-list FAILED: no main window";
        return { false, nullptr };
    }
    const QString desc = win->describeExternFileList();
    const int scans = unusedField( desc, QStringLiteral( "scans" ) );
    const int last = s_lastFileListScans;
    s_lastFileListScans = scans;

    bool ok = true;
    auto check = [&]( int want, const char *key ) {
        if( want < 0 ) return;
        const int got = unusedField( desc, QLatin1String( key ) );
        if( got != want ) {
            qWarning().noquote() << "assert-file-list FAILED:" << key << "is" << got
                                 << "expected" << want << "—" << desc;
            ok = false;
        }
    };
    check( files_,  "files" );
    check( assets_, "assets" );
    check( media_,  "media" );
    check( unused_, "unused" );
    if( scansSinceLast_ >= 0 ) {
        if( last < 0 || scans - last != scansSinceLast_ ) {
            qWarning().noquote() << "assert-file-list FAILED: scans since the last"
                                 << "assert-file-list is" << ( last < 0 ? -1 : scans - last )
                                 << "expected" << scansSinceLast_ << "—" << desc;
            ok = false;
        }
    }
    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
        qWarning().noquote() << "assert-file-list FAILED: expected" << contains_
                             << "in" << desc;
        ok = false;
    }
    if( !absent_.isEmpty() && desc.contains( absent_ ) ) {
        qWarning().noquote() << "assert-file-list FAILED: did not expect" << absent_
                             << "in" << desc;
        ok = false;
    }
    if( ok ) qDebug().noquote() << "assert-file-list: OK —" << desc;
    return { ok, nullptr };   // assertions are not undoable
}

void SAssertFileListAction::writeXml( QDomElement &elem ) const
{
    if( files_ >= 0 )  elem.setAttribute( "files", files_ );
    if( assets_ >= 0 ) elem.setAttribute( "assets", assets_ );
    if( media_ >= 0 )  elem.setAttribute( "media", media_ );
    if( unused_ >= 0 ) elem.setAttribute( "unused", unused_ );
    if( scansSinceLast_ >= 0 ) elem.setAttribute( "scansSinceLast", scansSinceLast_ );
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
}

bool SAssertFileListAction::readXml( const QDomElement &elem, int )
{
    files_    = elem.attribute( "files", "-1" ).toInt();
    assets_   = elem.attribute( "assets", "-1" ).toInt();
    media_    = elem.attribute( "media", "-1" ).toInt();
    unused_   = elem.attribute( "unused", "-1" ).toInt();
    scansSinceLast_ = elem.attribute( "scansSinceLast", "-1" ).toInt();
    contains_ = elem.attribute( "contains", "" );
    absent_   = elem.attribute( "absent", "" );
    return true;
}

static const bool s_reg_assert_file_list = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-file-list" ),
        []{ return new SAssertFileListAction; } ), true );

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
