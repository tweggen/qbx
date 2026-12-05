#include "app/testkit/svaultreftestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/model/sexternfile.h"
#include "app/model/sproject.h"
#include "app/servicesui/smissingsamplesdialog.h"
#include "app/shell/sapplication.h"
#include "app/shell/svaultrefactions.h"

#include <QDebug>
#include <QDir>
#include <QDomElement>
#include <QFileInfo>
#include <QPushButton>
#include <QFile>
#include <QRegularExpression>

#include <algorithm>

QString SAssertVaultRefsAction::describe( SProject *project )
{
    if( !project ) return QString();
    QStringList missing;
    for( const SProject::MissingVaultRef &m : project->missingVaultRefs() )
        missing << m.ref.hash + QLatin1Char( '@' ) + m.where;
    std::sort( missing.begin(), missing.end() );

    QStringList waves;
    int placeholders = 0;
    for( SExternFile *xf : project->externFiles() ) {
        if( !xf ) continue;
        const SVaultRef &r = xf->vaultRef();
        if( r.hash.isEmpty() ) continue;
        if( xf->isMissing() ) ++placeholders;
        waves << QStringLiteral( "%1:%2:%3:%4" )
                     .arg( r.name, r.hash, r.hint )
                     .arg( xf->isMissing() ? 1 : 0 );
    }
    std::sort( waves.begin(), waves.end() );
    return QStringLiteral( "missing=%1|missingList=%2|vaultWaves=%3|placeholders=%4|waves=%5|find=%6" )
        .arg( missing.size() )
        .arg( missing.join( QLatin1Char( ';' ) ) )
        .arg( waves.size() )
        .arg( placeholders )
        .arg( waves.join( QLatin1Char( ';' ) ), SFindMissingAction::lastResult() );
}

SApplyResult SAssertVaultRefsAction::apply( SProject *project )
{
    const QString d = describe( project );
    QStringList fails;
    for( const QString &key : { QStringLiteral( "missing" ), QStringLiteral( "vaultWaves" ),
                               QStringLiteral( "placeholders" ) } ) {
        if( !want_.contains( key ) ) continue;
        QString got;
        for( const QString &part : d.split( QLatin1Char( '|' ) ) )
            if( part.startsWith( key + QLatin1Char( '=' ) ) ) { got = part.mid( key.size() + 1 ); break; }
        if( got != want_.value( key ) )
            fails << QStringLiteral( "%1=%2, expected %3" ).arg( key, got, want_.value( key ) );
    }
    if( want_.contains( "contains" ) && !d.contains( want_.value( "contains" ) ) )
        fails << QStringLiteral( "does not contain '%1'" ).arg( want_.value( "contains" ) );
    if( want_.contains( "absent" ) && d.contains( want_.value( "absent" ) ) )
        fails << QStringLiteral( "contains '%1'" ).arg( want_.value( "absent" ) );
    if( !fails.isEmpty() ) {
        qWarning().noquote() << "assert-vault-refs: FAILED -" << fails.join( QStringLiteral( "; " ) )
                             << "-- got:" << d;
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-vault-refs: PASS -" << d;
    return { true, nullptr };
}

void SAssertVaultRefsAction::writeXml( QDomElement &elem ) const
{
    for( auto it = want_.cbegin(); it != want_.cend(); ++it )
        elem.setAttribute( it.key(), it.value() );
}

bool SAssertVaultRefsAction::readXml( const QDomElement &elem, int )
{
    want_.clear();
    for( const QString &k : knownAttributes() )
        if( elem.hasAttribute( k ) ) want_.insert( k, elem.attribute( k ) );
    return !want_.isEmpty();
}

// --- assert-file-matches ---------------------------------------------------

namespace {

bool matchesIn( const QString &path, const QRegularExpression &re, QStringList *out )
{
    QFile f( path );
    if( !f.open( QIODevice::ReadOnly ) ) return false;
    const QString text = QString::fromUtf8( f.readAll() );
    out->clear();
    auto it = re.globalMatch( text );
    while( it.hasNext() ) *out << it.next().captured( 0 );
    std::sort( out->begin(), out->end() );
    return true;
}

}  // namespace

SApplyResult SAssertFileMatchesAction::apply( SProject * )
{
    const QRegularExpression re( pattern_, QRegularExpression::DotMatchesEverythingOption );
    if( !re.isValid() ) {
        qWarning().noquote() << "assert-file-matches: bad pattern" << pattern_ << re.errorString();
        return { false, nullptr };
    }
    QStringList got, want;
    if( !matchesIn( actual_, re, &got ) ) {
        qWarning().noquote() << "assert-file-matches: cannot read" << actual_;
        return { false, nullptr };
    }
    if( count_ >= 0 && got.size() != count_ ) {
        qWarning().noquote() << "assert-file-matches: FAILED -" << got.size()
                             << "match(es) in" << actual_ << ", expected" << count_ << ":"
                             << got.join( QStringLiteral( " || " ) );
        return { false, nullptr };
    }
    if( !expected_.isEmpty() ) {
        if( !matchesIn( expected_, re, &want ) ) {
            qWarning().noquote() << "assert-file-matches: cannot read" << expected_;
            return { false, nullptr };
        }
        if( got != want ) {
            qWarning().noquote() << "assert-file-matches: FAILED -" << actual_ << "has"
                                 << got.join( QStringLiteral( " || " ) ) << "--" << expected_
                                 << "has" << want.join( QStringLiteral( " || " ) );
            return { false, nullptr };
        }
    }
    qDebug().noquote() << "assert-file-matches: PASS -" << got.size() << "match(es) of"
                       << pattern_;
    return { true, nullptr };
}

void SAssertFileMatchesAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "actual", actual_ );
    if( !expected_.isEmpty() ) elem.setAttribute( "expected", expected_ );
    elem.setAttribute( "pattern", pattern_ );
    if( count_ >= 0 ) elem.setAttribute( "count", count_ );
}

bool SAssertFileMatchesAction::readXml( const QDomElement &elem, int )
{
    actual_   = elem.attribute( "actual" );
    expected_ = elem.attribute( "expected" );
    pattern_  = elem.attribute( "pattern" );
    count_    = elem.attribute( "count", "-1" ).toInt();
    // Nothing to compare against and no count: it would assert nothing.
    return !actual_.isEmpty() && !pattern_.isEmpty() && ( !expected_.isEmpty() || count_ >= 0 );
}

// --- missing-samples-dialog (QBX-368) ------------------------------------------

SApplyResult SMissingSamplesDialogAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };
    // The dialog the main window exec()s after a load, over the same project
    // -- built, never shown.
    SMissingSamplesDialog dlg( project, nullptr );
    QStringList fails;
    if( want_.contains( "findEnabled" ) ) {
        // Read off the button itself: the seam must not recompute the rule.
        QPushButton *b = dlg.findChild<QPushButton *>( QStringLiteral( "missingSamplesFind" ) );
        const QString got = b && b->isEnabled() ? QStringLiteral( "1" ) : QStringLiteral( "0" );
        if( got != want_.value( "findEnabled" ) )
            fails << QStringLiteral( "findEnabled=%1, expected %2" ).arg( got, want_.value( "findEnabled" ) );
    }
    if( want_.contains( "find" ) ) {
        const QString base = SApplication::app().testOutputDir().isEmpty()
                                 ? QDir::currentPath()
                                 : SApplication::app().testOutputDir();
        QStringList folders;
        for( const QString &f : want_.value( "find" ).split( QLatin1Char( ';' ), Qt::SkipEmptyParts ) ) {
            const QString t = f.trimmed();
            folders << QDir::cleanPath( QFileInfo( t ).isAbsolute() ? t : QDir( base ).filePath( t ) );
        }
        dlg.setScriptedFolders( folders );
        dlg.setAddToVault( !want_.value( "into" ).isEmpty(), want_.value( "into" ) );
        if( !dlg.clickFindMissing() )
            fails << QStringLiteral( "Find missing... is disabled, it could not be clicked" );
    }
    const QString d = dlg.describe();
    const QString details = dlg.detailsText();
    for( const QString &key : { QStringLiteral( "rows" ), QStringLiteral( "findable" ) } ) {
        if( !want_.contains( key ) ) continue;
        QString got;
        for( const QString &part : d.split( QLatin1Char( '|' ) ) )
            if( part.startsWith( key + QLatin1Char( '=' ) ) ) { got = part.mid( key.size() + 1 ); break; }
        if( got != want_.value( key ) )
            fails << QStringLiteral( "%1=%2, expected %3" ).arg( key, got, want_.value( key ) );
    }
    if( want_.contains( "contains" ) && !d.contains( want_.value( "contains" ) ) )
        fails << QStringLiteral( "the dialog does not show '%1'" ).arg( want_.value( "contains" ) );
    if( want_.contains( "absent" ) && d.contains( want_.value( "absent" ) ) )
        fails << QStringLiteral( "the dialog shows '%1'" ).arg( want_.value( "absent" ) );
    if( want_.contains( "detailsContains" ) && !details.contains( want_.value( "detailsContains" ) ) )
        fails << QStringLiteral( "the details do not contain '%1'" ).arg( want_.value( "detailsContains" ) );
    if( want_.contains( "detailsAbsent" ) && details.contains( want_.value( "detailsAbsent" ) ) )
        fails << QStringLiteral( "the details contain '%1'" ).arg( want_.value( "detailsAbsent" ) );
    if( !fails.isEmpty() ) {
        qWarning().noquote() << "missing-samples-dialog: FAILED -" << fails.join( QStringLiteral( "; " ) )
                             << "-- got:" << d << "-- details:" << details;
        return { false, nullptr };
    }
    qDebug().noquote() << "missing-samples-dialog: PASS -" << d << "-- details:" << details;
    return { true, nullptr };
}

void SMissingSamplesDialogAction::writeXml( QDomElement &elem ) const
{
    for( auto it = want_.cbegin(); it != want_.cend(); ++it )
        elem.setAttribute( it.key(), it.value() );
}

bool SMissingSamplesDialogAction::readXml( const QDomElement &elem, int )
{
    want_.clear();
    for( const QString &k : knownAttributes() )
        if( elem.hasAttribute( k ) ) want_.insert( k, elem.attribute( k ) );
    return true;
}

static const bool s_reg_assertvaultrefs = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-vault-refs" ), [] { return new SAssertVaultRefsAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-file-matches" ), [] { return new SAssertFileMatchesAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "missing-samples-dialog" ), [] { return new SMissingSamplesDialogAction; } ),
    true );
