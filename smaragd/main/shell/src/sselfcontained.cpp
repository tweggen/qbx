#include "app/shell/sselfcontained.h"

#include "app/actions/sactionregistry.h"
#include "app/media/smediadrop.h"
#include "app/model/sexternfile.h"
#include "app/model/sfilepathref.h"
#include "app/model/sproject.h"
#include "app/model/svaultref.h"
#include "app/objects/sampler/ssamplerslots.h"
#include "app/shell/svault.h"
#include "app/shell/svaultindex.h"
#include "tw/core/twlog.h"

#include <QDebug>
#include <QDir>
#include <QDomElement>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSaveFile>
#include <QSet>
#include <QTextStream>

#include <algorithm>
#include <map>

namespace sselfcontained {

QString Report::line() const
{
    return QStringLiteral( "copied=%1 waves=%2 layers=%3 missing=%4 failed=%5 added=%6 present=%7" )
        .arg( copied ).arg( waves ).arg( layers ).arg( missing.size() ).arg( failed.size() )
        .arg( added ).arg( present );
}

bool applyChanges( SProject *project, const Changes &c, bool forward, QString *why )
{
    if( !project ) return false;
    // The extern files first: re-keyed in the dictionary and told their new
    // location (no reload -- the bytes are the same), the vault reference
    // set or cleared.
    int moved = 0;
    for( ; moved < c.waves.size(); ++moved ) {
        const WaveChange &w = c.waves.at( moved );
        const QString from = forward ? w.from : w.to;
        const QString to   = forward ? w.to : w.from;
        if( !w.wave || !project->relocateExternFile( from, to ) ) {
            if( why )
                *why = QStringLiteral( "the extern file %1 could not be re-pointed at %2" )
                           .arg( from, to );
            break;
        }
        w.wave->setVaultRef( forward ? w.after : w.before );
    }
    int restored = 0;
    bool ok = moved == c.waves.size();
    if( ok ) {
        for( ; restored < c.programs.size(); ++restored ) {
            const ProgramChange &p = c.programs.at( restored );
            QString w;
            if( !p.program || !p.program->restoreProgramState( forward ? p.after : p.before, &w ) ) {
                if( why ) *why = QStringLiteral( "a sampler program could not be rewritten: %1" ).arg( w );
                ok = false;
                break;
            }
        }
    }
    if( ok ) return true;
    // ALL OR NOTHING: put back what moved.
    for( int i = restored - 1; i >= 0; --i ) {
        const ProgramChange &p = c.programs.at( i );
        if( p.program ) p.program->restoreProgramState( forward ? p.before : p.after );
    }
    for( int i = moved - 1; i >= 0; --i ) {
        const WaveChange &w = c.waves.at( i );
        if( !w.wave ) continue;
        project->relocateExternFile( forward ? w.to : w.from, forward ? w.from : w.to );
        w.wave->setVaultRef( forward ? w.before : w.after );
    }
    return false;
}

namespace {

bool insideDir( const QString &abs, const QString &dir )
{
    return abs == dir || abs.startsWith( dir + QLatin1Char( '/' ) );
}

// The name a copy is given: the vault item's own name when the reference
// keeps one, else the file's.
QString copyName( const QString &local, const SVaultRef &ref )
{
    return !ref.name.isEmpty() ? QFileInfo( ref.name ).fileName() : QFileInfo( local ).fileName();
}

// Every extern file of the project, in key order (deterministic: the copies'
// "(2)" names follow it).
QList<QPair<QString, SExternFile *>> sortedExternFiles( const SProject *project )
{
    QList<QPair<QString, SExternFile *>> out;
    const QHash<QString, SExternFile *> &files = project->externFiles();
    for( auto it = files.constBegin(); it != files.constEnd(); ++it )
        if( it.value() ) out.append( qMakePair( it.key(), it.value() ) );
    std::sort( out.begin(), out.end(),
               []( const auto &a, const auto &b ) { return a.first < b.first; } );
    return out;
}

bool isVaultFile( const SExternFile *f )
{
    return f->vaultRef().isValid() || SVaultRef::isVaultSrc( f->getFileName() );
}

// Every file source of every program, keyed by src (sorted), so one src is
// copied once however many layers and programs play it.
struct SourceUse {
    SSamplerProgram::FileSource source;   // the first layer's (all resolve alike)
    int                         layers = 0;
};
std::map<QString, SourceUse> sourcesOf( const SProject *project )
{
    std::map<QString, SourceUse> out;
    for( SSamplerProgram *p : SSamplerProgram::programsOf( project ) )
        for( const SSamplerProgram::FileSource &f : p->fileSources() ) {
            SourceUse &u = out[f.src];
            if( u.layers == 0 ) u.source = f;
            ++u.layers;
        }
    return out;
}

// Each program whose layers name a key of `srcs`, rewritten (on a copy).
bool programChanges( const SProject *project, const QHash<QString, QString> &srcs,
                     Changes *c, int *layers, QStringList *failed )
{
    bool ok = true;
    for( SSamplerProgram *p : SSamplerProgram::programsOf( project ) ) {
        ProgramChange pc;
        int n = 0;
        QString why;
        if( !p->withSources( srcs, &pc.after, nullptr, &n, &why ) ) {
            *failed << QStringLiteral( "a NassauDigital program: %1" ).arg( why );
            ok = false;
            continue;
        }
        if( n == 0 ) continue;
        pc.program = p;
        pc.before  = p->programState();
        c->programs.append( pc );
        *layers += n;
    }
    return ok;
}

QString resolvedAgainstCwd( const QString &path )
{
    return QDir::cleanPath( QFileInfo( path ).absoluteFilePath() );
}

}  // namespace

// ============================================================ restore ===

namespace {

// THE INVERSE of make-self-contained, bundle-media-into-vault and plan 59
// V4's add-to-vault and convert-outside-media: every reference back where it
// was. Live-only (it holds the objects), not a verb; its own inverse moves
// them forward again.
class SMoveMediaRefsAction : public SAction
{
public:
    SMoveMediaRefsAction( const Changes &c, bool forward, const QString &what )
        : c_( c ), forward_( forward ), what_( what ) {}
    QString name() const override { return QStringLiteral( "move-media-refs" ); }
    SApplyResult apply( SProject *project ) override
    {
        QString why;
        if( !applyChanges( project, c_, forward_, &why ) ) {
            qWarning().noquote() << QStringLiteral( "%1 %2: REFUSED: %3" )
                                        .arg( what_, forward_ ? QStringLiteral( "(redo)" )
                                                              : QStringLiteral( "(undo)" ),
                                              why );
            return { false, nullptr };
        }
        qInfo().noquote() << QStringLiteral( "%1 %2: %3 extern file(s), %4 program(s)" )
                                 .arg( what_, forward_ ? QStringLiteral( "redone" )
                                                       : QStringLiteral( "undone" ) )
                                 .arg( c_.waves.size() ).arg( c_.programs.size() );
        return { true, new SMoveMediaRefsAction( c_, !forward_, what_ ) };
    }
    void writeXml( QDomElement & ) const override {}
    bool readXml( const QDomElement &, int ) override { return false; }

private:
    Changes c_;
    bool    forward_;
    QString what_;
};

}  // namespace

// ============================================================ the plans ===

void planIntoProject( SProject *project, const Filter &only, Plan *plan, Report *rep )
{
    const QString projectDir = QDir::cleanPath( project->projectDir() );
    const QString mediaDir   = QDir( projectDir ).filePath( QStringLiteral( "media" ) );
    const int copiesBefore   = plan->copies.size();
    QHash<QString, QString> copyOf;   // local source -> its copy

    // THE EXTERN FILES. Two references may not share one dictionary key, so a
    // copy whose name another extern file already holds (or that this pass
    // gave to another one) is not reused: its bytes go to "(2)".
    const auto files = sortedExternFiles( project );
    QSet<QString> keys;
    for( const auto &kv : files ) keys.insert( kv.first );
    QSet<QString> taken;
    for( const auto &kv : files ) {
        SExternFile *f = kv.second;
        const bool vault = isVaultFile( f );
        if( !vault && insideDir( resolvedAgainstCwd( kv.first ), projectDir ) ) continue;
        if( only && !only( resolvedAgainstCwd( f->isMissing() ? kv.first : f->getFileName() ) ) )
            continue;
        if( f->isMissing() ) {
            rep->missing << ( vault ? f->vaultRef().label() : kv.first );
            continue;
        }
        const QString local = f->getFileName();
        QString why;
        const QString to = smediadrop::materialiseIntoDir(
            local, copyName( local, f->vaultRef() ), mediaDir,
            [&]( const QString &t ) { return !keys.contains( t ) && !taken.contains( t ); }, &why );
        if( to.isEmpty() ) {
            rep->failed << QStringLiteral( "%1: %2" ).arg( local, why );
            continue;
        }
        taken.insert( to );
        plan->copies.insert( to );
        copyOf.insert( local, to );
        plan->c.waves.append( WaveChange{ f, kv.first, to, f->vaultRef(), SVaultRef() } );
    }

    // THE SAMPLER LAYER SOURCES: a vault source, or a file outside the folder,
    // becomes `file:<the copy, relative to the project file>`.
    for( const auto &kv : sourcesOf( project ) ) {
        const SSamplerProgram::FileSource &f = kv.second.source;
        if( !f.vault && !f.path.isEmpty() && insideDir( f.path, projectDir ) ) continue;
        if( only && !only( f.path ) ) continue;
        if( f.path.isEmpty() ) {
            rep->missing << ( f.vault ? f.ref.label() : f.src ) + QStringLiteral( " -- " ) + f.why;
            continue;
        }
        QString to = copyOf.value( f.path );
        if( to.isEmpty() ) {
            QString why;
            to = smediadrop::materialiseIntoDir( f.path, copyName( f.path, f.ref ), mediaDir, {},
                                                 &why );
            if( to.isEmpty() ) {
                rep->failed << QStringLiteral( "%1: %2" ).arg( f.path, why );
                continue;
            }
            copyOf.insert( f.path, to );
            plan->copies.insert( to );
        }
        plan->srcs.insert( f.src, QStringLiteral( "file:" )
                                      + SFilePathRef::toStored( to, project->projectFilePath() ) );
    }
    rep->copied += plan->copies.size() - copiesBefore;
}

QString addFileToVault( const QString &absLocal, const QString &into, bool sidecar,
                        bool *present, QString *why, QString *hashOut )
{
    SVaultIndex &idx = SVaultIndex::instance();
    if( present ) *present = false;
    if( !idx.isActive() ) {
        if( why ) *why = QStringLiteral( "no vault is open" );
        return QString();
    }
    QString err;
    const QString hash = SVaultIndex::hashFile( absLocal, &err );
    if( hash.isEmpty() ) {
        if( why ) *why = err.isEmpty() ? QStringLiteral( "cannot read %1" ).arg( absLocal ) : err;
        return QString();
    }
    if( hashOut ) *hashOut = hash;
    QString rel = idx.find( hash, QFileInfo( absLocal ).size() ).rel;
    if( !rel.isEmpty() ) {
        if( present ) *present = true;
    } else {
        const QString w = idx.copyIntoVault( absLocal, into, &rel );
        if( !w.isEmpty() ) {
            if( why ) *why = w;
            return QString();
        }
    }
    if( sidecar ) {
        // §3.4: "Add to vault" writes the item's sidecar. The one writer keeps
        // any tags and note the item already has (and merges a stray's).
        const QString w = idx.writeSidecar( rel, idx.tagsAt( rel ), idx.noteAt( rel ) );
        if( !w.isEmpty() )
            qWarning().noquote() << "vault: the sidecar of" << rel << "was not written:" << w;
    }
    return rel;
}

void planIntoVault( SProject *project, const QSet<QString> &files, const QString &into,
                    bool sidecar, Plan *plan, Report *rep )
{
    // One vault item per FILE: the vault's own copy when it has these bytes
    // anywhere (by hash), else a copy into `into`.
    QHash<QString, svaultref::Resolution> itemOf;   // local file -> the vault item
    auto vaultItem = [&]( const QString &abs ) -> svaultref::Resolution {
        auto it = itemOf.constFind( abs );
        if( it != itemOf.constEnd() ) return it.value();
        svaultref::Resolution r;
        bool present = false;
        QString why, hash;
        if( addFileToVault( abs, into, sidecar, &present, &why, &hash ).isEmpty() ) {
            rep->failed << QStringLiteral( "%1: %2" ).arg( abs, why );
            return r;
        }
        ++( present ? rep->present : rep->added );
        SVaultRef ref;
        ref.hash = hash;
        ref.size = QFileInfo( abs ).size();
        r = svaultref::resolve( ref );
        if( r.path.isEmpty() ) {
            rep->failed << QStringLiteral( "%1: %2" ).arg( abs, r.why );
            return r;
        }
        if( r.found.name.isEmpty() ) r.found.name = QFileInfo( abs ).fileName();
        itemOf.insert( abs, r );
        return r;
    };

    const auto ext = sortedExternFiles( project );
    QSet<QString> keys;
    for( const auto &kv : ext ) keys.insert( kv.first );
    for( const WaveChange &w : plan->c.waves ) keys.insert( w.to );
    for( const auto &kv : ext ) {
        SExternFile *f = kv.second;
        if( isVaultFile( f ) || f->isMissing() ) continue;
        const QString abs = resolvedAgainstCwd( kv.first );
        if( !files.contains( abs ) ) continue;
        const svaultref::Resolution r = vaultItem( abs );
        if( r.path.isEmpty() ) continue;
        if( keys.contains( r.path ) ) {
            rep->failed << QStringLiteral( "%1: the vault file %2 is already a file of this project" )
                               .arg( abs, r.path );
            continue;
        }
        keys.insert( r.path );
        plan->c.waves.append( WaveChange{ f, kv.first, r.path, f->vaultRef(), r.found } );
    }
    for( const auto &kv : sourcesOf( project ) ) {
        const SSamplerProgram::FileSource &f = kv.second.source;
        if( f.vault || f.path.isEmpty() || !files.contains( f.path ) ) continue;
        const svaultref::Resolution r = vaultItem( f.path );
        if( r.path.isEmpty() ) continue;
        plan->srcs.insert( f.src, SVaultRef::srcOf( r.found.hash ) );
    }
    rep->copied += itemOf.size();
}

SApplyResult finish( SProject *project, Plan *plan, Report *rep, const QString &verb )
{
    programChanges( project, plan->srcs, &plan->c, &rep->layers, &rep->failed );
    rep->waves = plan->c.waves.size();
    QString why;
    if( !plan->c.isEmpty() && !applyChanges( project, plan->c, true, &why ) ) {
        rep->failed << why;
        rep->waves = rep->layers = 0;
        qWarning().noquote() << QStringLiteral( "%1: REFUSED: %2" ).arg( verb, why );
        return { false, nullptr };
    }
    if( plan->c.isEmpty() ) return { true, nullptr };   // nothing moved: no undo step
    return { true, new SMoveMediaRefsAction( plan->c, false, verb ) };
}

QVector<OutsideFile> outsideFiles( const SProject *project )
{
    QVector<OutsideFile> out;
    if( !project || project->projectFilePath().isEmpty() ) return out;
    const QString projectDir = QDir::cleanPath( project->projectDir() );
    std::map<QString, OutsideFile> byPath;
    for( const auto &kv : sortedExternFiles( project ) ) {
        SExternFile *f = kv.second;
        if( isVaultFile( f ) ) continue;
        const QString abs = resolvedAgainstCwd( f->isMissing() ? kv.first : f->getFileName() );
        if( insideDir( abs, projectDir ) ) continue;
        OutsideFile &o = byPath[abs];
        o.path = abs;
        ++o.clips;
        o.missing = o.missing || f->isMissing();
    }
    for( const auto &kv : sourcesOf( project ) ) {
        const SSamplerProgram::FileSource &f = kv.second.source;
        if( f.vault ) continue;
        const QString abs = f.path.isEmpty() ? kv.first : f.path;
        if( !f.path.isEmpty() && insideDir( abs, projectDir ) ) continue;
        OutsideFile &o = byPath[abs];
        o.path = abs;
        o.layers += kv.second.layers;
        o.missing = o.missing || f.path.isEmpty();
    }
    for( const auto &kv : byPath ) out.append( kv.second );
    return out;
}

}  // namespace sselfcontained

using namespace sselfcontained;

namespace {

Report &lastMakeReport()
{
    static Report r;
    return r;
}

}  // namespace

// ================================================= make-self-contained ===

const Report &SMakeSelfContainedAction::lastReport()
{
    return lastMakeReport();
}

SApplyResult SMakeSelfContainedAction::apply( SProject *project )
{
    Report &rep = lastMakeReport();
    rep = Report();
    if( !project ) return { false, nullptr };
    if( project->projectFilePath().isEmpty() ) {
        qWarning().noquote() << "make-self-contained: REFUSED: the project has never been "
                                "saved, so it has no folder to copy into";
        return { false, nullptr };
    }
    Plan plan;
    planIntoProject( project, {}, &plan, &rep );
    const SApplyResult res = finish( project, &plan, &rep, name() );
    if( !res.applied ) return res;
    qInfo().noquote() << QStringLiteral( "make-self-contained: %1" ).arg( rep.line() );
    for( const QString &m : rep.missing )
        qWarning().noquote() << "make-self-contained: missing here, not copied:" << m;
    for( const QString &f : rep.failed )
        qWarning().noquote() << "make-self-contained: not copied:" << f;
    return res;
}

// ====================================================== export-bundle ===

SApplyResult SExportBundleAction::apply( SProject *project )
{
    Report rep;
    if( !project || path_.isEmpty() ) return { false, nullptr };
    const QString qxp       = resolvedAgainstCwd( path_ );
    const QString bundleDir = QFileInfo( qxp ).absolutePath();
    const QString mediaDir  = QDir( bundleDir ).filePath( QStringLiteral( "media" ) );
    if( QFileInfo::exists( qxp ) ) {
        qWarning().noquote() << "export-bundle: REFUSED:" << qxp
                             << "exists, and an export never overwrites";
        return { false, nullptr };
    }

    // EVERY ITEM MUST BE HERE: a bundle without one does not open as the
    // project does, which is the whole point of one. Checked before anything
    // is written.
    const auto files   = sortedExternFiles( project );
    const auto sources = sourcesOf( project );
    for( const auto &kv : files )
        if( kv.second->isMissing() )
            rep.missing << ( isVaultFile( kv.second ) ? kv.second->vaultRef().label() : kv.first );
    for( const auto &kv : sources )
        if( kv.second.source.path.isEmpty() )
            rep.missing << ( kv.second.source.vault ? kv.second.source.ref.label() : kv.first );
    if( !rep.missing.isEmpty() ) {
        qWarning().noquote() << "export-bundle: REFUSED:" << rep.missing.size()
                             << "item(s) are missing on this computer:"
                             << rep.missing.join( QStringLiteral( "; " ) );
        return { false, nullptr };
    }

    // Every item the project references -- inside its folder or not -- goes
    // into the bundle's media/: the bundle is a NEW folder, so nothing in it
    // is "already inside".
    SProject::MediaRewrite rw;
    rw.anchor = qxp;
    QHash<QString, QString> copyOf;
    QSet<QString> copies;
    auto copy = [&]( const QString &local, const SVaultRef &ref ) -> QString {
        QString to = copyOf.value( local );
        if( !to.isEmpty() ) return to;
        QString why;
        to = smediadrop::materialiseIntoDir( local, copyName( local, ref ), mediaDir, {}, &why );
        if( to.isEmpty() ) {
            rep.failed << QStringLiteral( "%1: %2" ).arg( local, why );
            return QString();
        }
        copyOf.insert( local, to );
        copies.insert( to );
        return to;
    };
    for( const auto &kv : files ) {
        const QString to = copy( kv.second->getFileName(), kv.second->vaultRef() );
        if( !to.isEmpty() ) rw.files.insert( kv.second, to );
    }
    for( const auto &kv : sources ) {
        const QString to = copy( kv.second.source.path, kv.second.source.ref );
        if( !to.isEmpty() )
            rw.srcs.insert( kv.first, QStringLiteral( "file:" ) + SFilePathRef::toStored( to, qxp ) );
        rep.layers += kv.second.layers;
    }
    rep.copied = copies.size();
    rep.waves  = rw.files.size();
    if( !rep.failed.isEmpty() ) {
        qWarning().noquote() << "export-bundle: FAILED, the project file is not written:"
                             << rep.failed.join( QStringLiteral( "; " ) );
        return { false, nullptr };
    }

    // The project, written with the rewrite set: the references name the
    // bundle's copies, relative to the bundle's own .qxp. The project itself
    // keeps its path, its references and its undo state.
    QSaveFile out( qxp );
    if( !out.open( QIODevice::WriteOnly | QIODevice::Text ) ) {
        qWarning().noquote() << "export-bundle: FAILED: cannot write" << qxp;
        return { false, nullptr };
    }
    project->setMediaRewrite( &rw );
    {
        QTextStream t( &out );
        project->serialize( t );
    }
    project->setMediaRewrite( nullptr );
    if( !out.commit() ) {
        qWarning().noquote() << "export-bundle: FAILED: cannot write" << qxp;
        return { false, nullptr };
    }
    qInfo().noquote() << QStringLiteral( "export-bundle: %1 -> %2" ).arg( rep.line(), qxp );
    return { true, nullptr };
}

void SExportBundleAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "path", path_ );
}

bool SExportBundleAction::readXml( const QDomElement &elem, int )
{
    path_ = elem.attribute( "path" );
    return !path_.isEmpty();
}

// ============================================ bundle-media-into-vault ===

SApplyResult SBundleMediaIntoVaultAction::apply( SProject *project )
{
    Report rep;
    if( !project ) return { false, nullptr };
    if( !SVaultIndex::instance().isActive() ) {
        qWarning().noquote() << "bundle-media-into-vault: REFUSED: no vault is open";
        return { false, nullptr };
    }
    if( project->projectFilePath().isEmpty() ) {
        qWarning().noquote() << "bundle-media-into-vault: REFUSED: an untitled project has no "
                                "media/ folder";
        return { false, nullptr };
    }
    const QString projectDir = QDir::cleanPath( project->projectDir() );
    const QString mediaDir   = QDir( projectDir ).filePath( QStringLiteral( "media" ) );
    const QString into =
        into_.isEmpty() ? QFileInfo( projectDir ).fileName() : into_;

    // Every file of media/ a clip or a layer uses (not through a vault
    // reference already) becomes a vault item.
    QSet<QString> files;
    for( const auto &kv : sortedExternFiles( project ) ) {
        if( isVaultFile( kv.second ) || kv.second->isMissing() ) continue;
        const QString abs = resolvedAgainstCwd( kv.first );
        if( insideDir( abs, mediaDir ) ) files.insert( abs );
    }
    for( const auto &kv : sourcesOf( project ) ) {
        const SSamplerProgram::FileSource &f = kv.second.source;
        if( !f.vault && !f.path.isEmpty() && insideDir( f.path, mediaDir ) ) files.insert( f.path );
    }
    Plan plan;
    planIntoVault( project, files, into, false, &plan, &rep );
    const SApplyResult res = finish( project, &plan, &rep, name() );
    if( !res.applied ) return res;
    qInfo().noquote() << QStringLiteral( "bundle-media-into-vault: %1 (into %2)" )
                             .arg( rep.line(), into );
    for( const QString &f : rep.failed )
        qWarning().noquote() << "bundle-media-into-vault: not moved:" << f;
    return res;
}

void SBundleMediaIntoVaultAction::writeXml( QDomElement &elem ) const
{
    if( !into_.isEmpty() ) elem.setAttribute( "into", into_ );
}

bool SBundleMediaIntoVaultAction::readXml( const QDomElement &elem, int )
{
    into_ = elem.attribute( "into" );
    return true;
}

// ============================================= export-sampler-program ===

SApplyResult SExportSamplerProgramAction::apply( SProject *project )
{
    Report rep;
    if( !project || path_.isEmpty() ) return { false, nullptr };
    QString why;
    SSamplerProgram *prog =
        ssampler::programAt( project, pathRoot(), trackPath_, slotIndex_, false, &why );
    auto refuse = [&]( const QString &w ) -> SApplyResult {
        qWarning().noquote() << QStringLiteral( "export-sampler-program: track %1 slot %2: "
                                                "REFUSED: %3" )
                                    .arg( trackPath_ ).arg( slotIndex_ ).arg( w );
        return { false, nullptr };
    };
    if( !prog ) return refuse( why );
    if( !prog->isReadable() ) return refuse( prog->loadError() );
    const QString file     = resolvedAgainstCwd( path_ );
    const QString audioDir = QDir( QFileInfo( file ).absolutePath() ).filePath( QStringLiteral( "audio" ) );
    if( QFileInfo::exists( file ) )
        return refuse( QStringLiteral( "%1 exists, and an export never overwrites" ).arg( file ) );

    // A live asset link would be baked to audio (DESIGN §10): not built.
    const audio::twSamplerProgramModel &m = prog->model();
    for( std::uint32_t z : m.zoneIds() )
        for( std::uint32_t id : m.layerIds( z ) ) {
            std::string s;
            m.value( audio::twSamplerScope::Layer, id, "src", &s );
            if( s.compare( 0, 5, "link:" ) == 0 )
                return refuse( QStringLiteral( "layer %1 plays a live asset link (%2); baking it to "
                                               "audio at export is not built" )
                                   .arg( id ).arg( QString::fromStdString( s ) ) );
        }
    const QVector<SSamplerProgram::FileSource> sources = prog->fileSources();
    for( const SSamplerProgram::FileSource &f : sources )
        if( f.path.isEmpty() )
            rep.missing << ( f.vault ? f.ref.label() : f.src ) + QStringLiteral( " -- " ) + f.why;
    if( !rep.missing.isEmpty() )
        return refuse( QStringLiteral( "missing on this computer: %1" )
                           .arg( rep.missing.join( QStringLiteral( "; " ) ) ) );

    QHash<QString, QString> srcs;
    QSet<QString> copies;
    for( const SSamplerProgram::FileSource &f : sources ) {
        if( srcs.contains( f.src ) ) continue;
        const QString to =
            smediadrop::materialiseIntoDir( f.path, copyName( f.path, f.ref ), audioDir, {}, &why );
        if( to.isEmpty() ) return refuse( QStringLiteral( "%1: %2" ).arg( f.path, why ) );
        copies.insert( to );
        srcs.insert( f.src, QStringLiteral( "file:audio/" ) + QFileInfo( to ).fileName() );
    }
    std::string applied;
    SSamplerProgram::ProgramState st;
    if( !prog->withSources( srcs, &st, &applied, &rep.layers, &why ) ) return refuse( why );
    if( applied.empty() ) applied = m.toXml();

    QSaveFile out( file );
    if( !out.open( QIODevice::WriteOnly ) ) return refuse( QStringLiteral( "cannot write %1" ).arg( file ) );
    out.write( applied.data(), (qint64) applied.size() );
    if( !out.commit() ) return refuse( QStringLiteral( "cannot write %1" ).arg( file ) );
    rep.copied = copies.size();
    qInfo().noquote() << QStringLiteral( "export-sampler-program: %1 -> %2" ).arg( rep.line(), file );
    return { true, nullptr };
}

void SExportSamplerProgramAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "path", path_ );
}

bool SExportSamplerProgramAction::readXml( const QDomElement &elem, int )
{
    trackPath_ = elem.attribute( "trackPath", QStringLiteral( "0" ) );
    slotIndex_ = elem.attribute( "slotIndex", QStringLiteral( "0" ) ).toInt();
    path_      = elem.attribute( "path" );
    return !path_.isEmpty();
}

static const bool s_reg_selfcontained = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "make-self-contained" ), [] { return new SMakeSelfContainedAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "export-bundle" ), [] { return new SExportBundleAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "bundle-media-into-vault" ),
        [] { return new SBundleMediaIntoVaultAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "export-sampler-program" ),
        [] { return new SExportSamplerProgramAction; } ),
    true );
