#include "app/shell/sdrumkitreportdialog.h"

#include "app/shell/sapplication.h"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFont>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

// The report of "Build drum kit from folder…" (QBX-351 stage 3). See the
// header; the grammar it reads heads objects/sampler's sdrumkitmap.cpp.

namespace {

QPointer<SDrumKitReportDialog> &currentDialog()
{
    static QPointer<SDrumKitReportDialog> d;
    return d;
}

// "closed-hat" -> "Closed hat": the planner's spelling, in words. Generic drum
// vocabulary only, like the planner's (the legal rule of 2026-12-03).
QString soundWords( const QString &role )
{
    if( role.isEmpty() || role == QLatin1String( "-" ) ) return QStringLiteral( "-" );
    QString s = role;
    s.replace( QLatin1Char( '-' ), QLatin1Char( ' ' ) );
    s[0] = s[0].toUpper();
    return s;
}

QString noteName( int key )
{
    // The sampler editor's spelling (samplerui's ssamplerzones::keyName):
    // middle C, key 60, is C4.
    static const char *const kNames[12] = { "C",  "C#", "D",  "D#", "E",  "F",
                                            "F#", "G",  "G#", "A",  "A#", "B" };
    if( key < 0 || key > 127 ) return QStringLiteral( "-" );
    return QString::fromLatin1( kNames[key % 12] ) + QString::number( key / 12 - 1 );
}

// One line of the grammar as fields. A FILE NAME may hold a '|': the file is
// everything from `file=` up to the next field the grammar knows.
QHash<QString, QString> fieldsOf( const QString &line )
{
    static const QStringList known = {
        QStringLiteral( "key" ),          QStringLiteral( "role" ),
        QStringLiteral( "file" ),         QStringLiteral( "layer" ),
        QStringLiteral( "vel" ),          QStringLiteral( "rr" ),
        QStringLiteral( "choke" ),        QStringLiteral( "by" ),
        QStringLiteral( "overflow" ),     QStringLiteral( "unclassified" ),
        QStringLiteral( "ambiguous" ),    QStringLiteral( "by-audio" ),
        QStringLiteral( "features" ),     QStringLiteral( "name-ambiguous" ),
        QStringLiteral( "split-by-sound" ), QStringLiteral( "not-one-shot" ),
        QStringLiteral( "no-free-key" ),  QStringLiteral( "not-extracted" ) };
    QHash<QString, QString> out;
    QString last;
    for( const QString &part : line.split( QLatin1Char( '|' ) ) ) {
        const int eq = part.indexOf( QLatin1Char( '=' ) );
        const QString name = eq < 0 ? part : part.left( eq );
        if( !last.isEmpty() && !known.contains( name ) ) {
            out[last] += QLatin1Char( '|' ) + part;   // a '|' inside a value
            continue;
        }
        // `features=` follows both by-audio and split-by-sound; the first wins.
        if( out.contains( name ) ) {
            last.clear();
            continue;
        }
        out.insert( name, eq < 0 ? QString() : part.mid( eq + 1 ) );
        last = name == QLatin1String( "file" ) ? name : QString();
    }
    return out;
}

QString orList( const QString &slashed )
{
    QStringList words;
    for( const QString &c : slashed.split( QLatin1Char( '/' ), Qt::SkipEmptyParts ) )
        words << soundWords( c ).toLower();
    return words.join( QCoreApplication::translate( "SDrumKitReportDialog", " or " ) );
}

QString tr_( const char *text )
{
    return QCoreApplication::translate( "SDrumKitReportDialog", text );
}

}  // namespace

QVector<SDrumKitReportDialog::Row> SDrumKitReportDialog::rowsOf( const QStringList &report )
{
    QVector<Row> rows;
    for( const QString &line : report ) {
        if( line.startsWith( QLatin1String( "summary|" ) ) ) continue;
        if( line.startsWith( QLatin1String( "samples|" ) ) ) continue;   // samplesOf()
        if( line.startsWith( QLatin1String( "archive|" ) ) ) continue;   // samplesOf()
        const QHash<QString, QString> f = fieldsOf( line );
        Row r;
        bool ok = false;
        r.key   = f.value( QStringLiteral( "key" ) ).toInt( &ok );
        if( !ok ) r.key = -1;
        r.note  = noteName( r.key );
        r.sound = soundWords( f.value( QStringLiteral( "role" ) ) );
        r.file  = f.value( QStringLiteral( "file" ) );

        QStringList detail;
        const QString layer = f.value( QStringLiteral( "layer" ) );
        if( !layer.isEmpty() && layer != QLatin1String( "1/1" ) )
            detail << tr_( "layer %1" ).arg( layer );
        const QString vel = f.value( QStringLiteral( "vel" ) );
        if( !vel.isEmpty() && vel != QLatin1String( "1-127" ) )
            detail << tr_( "velocity %1" ).arg( vel );
        const QString rr = f.value( QStringLiteral( "rr" ) );
        if( !rr.isEmpty() && rr != QLatin1String( "0" ) ) detail << tr_( "round robin" );
        const QString choke = f.value( QStringLiteral( "choke" ) );
        if( !choke.isEmpty() && choke != QLatin1String( "0" ) )
            detail << tr_( "choke group %1" ).arg( choke );
        r.detail = detail.join( QStringLiteral( ", " ) );

        // THE MARK: the first that applies, the ones that leave a file
        // unmapped first.
        if( f.contains( QStringLiteral( "not-extracted" ) ) ) {
            // QBX-351 stage 4: an entry of the archive the decompressor
            // refused (Deflate64, encrypted, a path leaving the folder, …).
            r.mark   = QStringLiteral( "not-extracted" );
            r.remark = tr_( "Not mapped: the archive's entry could not be extracted (%1)." )
                           .arg( f.value( QStringLiteral( "not-extracted" ) ) );
        } else if( f.contains( QStringLiteral( "not-one-shot" ) ) ) {
            r.mark = QStringLiteral( "not-one-shot" );
            const QString why = f.value( QStringLiteral( "not-one-shot" ) );
            r.remark = why == QLatin1String( "loop" )
                           ? tr_( "Not mapped: the name says loop." )
                           : tr_( "Not mapped: %1 is too long for a one-shot." )
                                 .arg( QString( why ).replace( QLatin1String( "s" ),
                                                               QLatin1String( " s" ) ) );
        } else if( f.contains( QStringLiteral( "no-free-key" ) ) ) {
            r.mark   = QStringLiteral( "no-free-key" );
            r.remark = tr_( "Not mapped: no key was free." );
        } else if( f.contains( QStringLiteral( "unclassified" ) ) ) {
            r.mark   = QStringLiteral( "unclassified" );
            r.remark = tr_( "The name says no drum: it is on a free key, move it where it belongs." );
        } else if( f.contains( QStringLiteral( "ambiguous" ) ) ) {
            r.mark   = QStringLiteral( "ambiguous" );
            r.remark = tr_( "The name could be %1: it is on a free key, move it where it belongs." )
                           .arg( orList( f.value( QStringLiteral( "ambiguous" ) ) ) );
        } else if( f.contains( QStringLiteral( "by-audio" ) ) ) {
            r.mark = QStringLiteral( "by-audio" );
            const QString cands = f.value( QStringLiteral( "name-ambiguous" ) );
            r.remark = cands.isEmpty()
                           ? tr_( "The name says no drum; its sound says %1." ).arg( r.sound.toLower() )
                           : tr_( "The name could be %1; its sound says %2." )
                                 .arg( orList( cands ), r.sound.toLower() );
        } else if( f.contains( QStringLiteral( "split-by-sound" ) ) ) {
            r.mark   = QStringLiteral( "split-by-sound" );
            r.remark = tr_( "The name says only hat; its decay says %1." ).arg( r.sound.toLower() );
        } else if( f.contains( QStringLiteral( "overflow" ) ) ) {
            r.mark   = QStringLiteral( "overflow" );
            // QBX-381: a further sound of its role, on a free key near the
            // role's own (or on top when none is near).
            r.remark = tr_( "Another %1: on a free key near its family's own." ).arg( r.sound.toLower() );
        }
        rows << r;
    }
    return rows;
}

QString SDrumKitReportDialog::summaryOf( const QString &folderName, const QString &where,
                                         const QStringList &report )
{
    QHash<QString, int> n;
    if( !report.isEmpty() && report.first().startsWith( QLatin1String( "summary|" ) ) )
        for( const QString &part : report.first().split( QLatin1Char( '|' ) ) ) {
            const int eq = part.indexOf( QLatin1Char( '=' ) );
            if( eq > 0 ) n.insert( part.left( eq ), part.mid( eq + 1 ).toInt() );
        }
    QString s = tr_( "%1 sounds from “%2” on %3 keys of “%4”." )
                    .arg( n.value( QStringLiteral( "mapped" ) ) )
                    .arg( folderName )
                    .arg( n.value( QStringLiteral( "zones" ) ) )
                    .arg( where );
    QStringList look;
    auto count = [&]( const char *field, const char *one, const char *many ) {
        const int c = n.value( QString::fromLatin1( field ) );
        if( c == 1 ) look << tr_( one );
        else if( c > 1 ) look << tr_( many ).arg( c );
    };
    count( "unclassified", "1 unclassified", "%1 unclassified" );
    count( "ambiguous", "1 ambiguous", "%1 ambiguous" );
    count( "by-audio", "1 placed by its sound", "%1 placed by their sound" );
    count( "split-by-sound", "1 hat split by its sound", "%1 hats split by their sound" );
    count( "not-one-shot", "1 not a one-shot", "%1 not one-shots" );
    count( "no-free-key", "1 without a free key", "%1 without a free key" );
    if( !look.isEmpty() )
        s += QLatin1Char( ' ' ) + tr_( "Marked below: %1." ).arg( look.join( QStringLiteral( ", " ) ) );
    const int skipped = n.value( QStringLiteral( "skipped" ) );
    if( skipped == 1 )
        s += QLatin1Char( ' ' ) + tr_( "1 file skipped (hidden, not audio, or unreadable)." );
    else if( skipped > 1 )
        s += QLatin1Char( ' ' ) + tr_( "%1 files skipped (hidden, not audio, or unreadable)." ).arg( skipped );
    return s;
}

QString SDrumKitReportDialog::samplesOf( const QStringList &report )
{
    QString line, archive;
    for( const QString &l : report ) {
        if( l.startsWith( QLatin1String( "samples|" ) ) ) line = l;
        if( l.startsWith( QLatin1String( "archive|" ) ) ) archive = l;
    }
    auto fieldsOfLine = []( const QString &l ) {
        QHash<QString, QString> f;
        for( const QString &part : l.split( QLatin1Char( '|' ) ) ) {
            const int eq = part.indexOf( QLatin1Char( '=' ) );
            if( eq > 0 ) f.insert( part.left( eq ), part.mid( eq + 1 ) );
        }
        return f;
    };
    // A ZIP (QBX-351 stage 4): what the archive brought into the project,
    // which is where the kit plays from (the samples line then counts them
    // as in place, which says nothing a user needs).
    if( !archive.isEmpty() ) {
        const QHash<QString, QString> a = fieldsOfLine( archive );
        const int files   = a.value( QStringLiteral( "files" ) ).toInt();
        const int reused  = a.value( QStringLiteral( "reused" ) ).toInt();
        const int refused = a.value( QStringLiteral( "refused" ) ).toInt();
        QString t = files == 1 ? tr_( "1 file extracted from the archive into the project, in “%1”" )
                               : tr_( "%1 files extracted from the archive into the project, in “%2”" )
                                     .arg( files );
        t = t.arg( a.value( QStringLiteral( "into" ) ) );
        if( reused == 1 ) t += tr_( " (1 was there already)" );
        else if( reused > 1 ) t += tr_( " (%1 were there already)" ).arg( reused );
        if( refused == 1 ) t += tr_( "; 1 entry could not be extracted" );
        else if( refused > 1 ) t += tr_( "; %1 entries could not be extracted" ).arg( refused );
        return t + QLatin1Char( '.' );
    }
    if( line.isEmpty() ) return QString();
    const QHash<QString, QString> f = fieldsOfLine( line );
    const int copied = f.value( QStringLiteral( "copied" ) ).toInt();
    const int reused = f.value( QStringLiteral( "reused" ) ).toInt();
    const int vault  = f.value( QStringLiteral( "vault" ) ).toInt();
    const int here   = f.value( QStringLiteral( "in-place" ) ).toInt();
    QStringList s;
    if( copied + reused > 0 ) {
        QString t = copied + reused == 1 ? tr_( "1 sample copied into the project, in “%1”" )
                                         : tr_( "%1 samples copied into the project, in “%2”" )
                                               .arg( copied + reused );
        t = t.arg( f.value( QStringLiteral( "into" ) ) );
        if( reused == 1 ) t += tr_( " (1 was there already)" );
        else if( reused > 1 ) t += tr_( " (%1 were there already)" ).arg( reused );
        s << t;
    }
    if( vault == 1 ) s << tr_( "1 sample from your vault, referenced there" );
    else if( vault > 1 ) s << tr_( "%1 samples from your vault, referenced there" ).arg( vault );
    if( here == 1 ) s << tr_( "1 sample already in the project, used where it is" );
    else if( here > 1 ) s << tr_( "%1 samples already in the project, used where they are" ).arg( here );
    return s.isEmpty() ? QString() : s.join( QStringLiteral( "; " ) ) + QLatin1Char( '.' );
}

SDrumKitReportDialog::SDrumKitReportDialog( QWidget *parent, const QString &folder,
                                            const QString &where, const QStringList &report )
    : QDialog( parent )
{
    setAttribute( Qt::WA_DeleteOnClose );
    setObjectName( QStringLiteral( "drumKitReport" ) );
    setModal( false );
    const QString folderName = QFileInfo( folder ).fileName();
    setWindowTitle( tr( "Drum kit from “%1”" ).arg( folderName ) );

    summary_ = summaryOf( folderName, where, report );
    samples_ = samplesOf( report );
    rows_    = rowsOf( report );

    auto *layout = new QVBoxLayout( this );
    headline_ = new QLabel( summary_, this );
    headline_->setWordWrap( true );
    layout->addWidget( headline_ );
    // WHERE THE SAMPLES WENT (QBX-371): copied into the project, referenced
    // in the vault, or used where they are.
    if( !samples_.isEmpty() ) {
        auto *where = new QLabel( samples_, this );
        where->setWordWrap( true );
        layout->addWidget( where );
    }

    table_ = new QTreeWidget( this );
    table_->setRootIsDecorated( false );
    table_->setColumnCount( 5 );
    table_->setHeaderLabels( { tr( "Key" ), tr( "Sound" ), tr( "File" ), tr( "Details" ), tr( "Look at" ) } );
    table_->setUniformRowHeights( true );
    table_->setSelectionMode( QAbstractItemView::NoSelection );
    for( const Row &r : rows_ ) {
        auto *item = new QTreeWidgetItem( table_ );
        item->setText( 0, r.key < 0 ? QStringLiteral( "-" )
                                    : QStringLiteral( "%1 (%2)" ).arg( r.key ).arg( r.note ) );
        item->setText( 1, r.sound );
        item->setText( 2, r.file );
        item->setText( 3, r.detail );
        item->setText( 4, r.remark );
        item->setToolTip( 4, r.remark );
        if( !r.mark.isEmpty() ) {
            // MARKED: the whole row in bold, so it is found without reading
            // every remark (the application palette, so a theme keeps it).
            QFont f = table_->font();
            f.setBold( true );
            for( int c = 0; c < 5; ++c ) item->setFont( c, f );
        }
    }
    table_->header()->setStretchLastSection( true );
    for( int c = 0; c < 4; ++c ) table_->resizeColumnToContents( c );
    layout->addWidget( table_, 1 );

    auto *foot = new QLabel( tr( "Undo takes the whole kit back." ), this );
    layout->addWidget( foot );
    auto *buttons = new QDialogButtonBox( QDialogButtonBox::Close, this );
    connect( buttons, &QDialogButtonBox::rejected, this, &QDialog::close );
    layout->addWidget( buttons );
    resize( 760, 480 );
}

SDrumKitReportDialog *SDrumKitReportDialog::showReport( QWidget *parent, const QString &folder,
                                                        const QString &where,
                                                        const QStringList &report )
{
    // ONE report at a time: a new kit's report replaces the last one.
    if( SDrumKitReportDialog *old = currentDialog().data() ) old->close();
    auto *d = new SDrumKitReportDialog( parent ? parent->window() : nullptr, folder, where, report );
    currentDialog() = d;
    // The suite never shows a window: built, described, not shown.
    if( !SApplication::app().isTestCaseMode() ) {
        d->show();
        d->raise();
        d->activateWindow();
    }
    return d;
}

SDrumKitReportDialog *SDrumKitReportDialog::current()
{
    SDrumKitReportDialog *d = currentDialog().data();
    return ( d && !d->closed_ ) ? d : nullptr;
}

void SDrumKitReportDialog::closeEvent( QCloseEvent *e )
{
    // CLOSED MEANS GONE before the deferred delete (WA_DeleteOnClose deletes
    // through deleteLater, which a --test-case run may never deliver).
    closed_ = true;
    if( currentDialog().data() == this ) currentDialog() = nullptr;
    QDialog::closeEvent( e );
}

QString SDrumKitReportDialog::describe() const
{
    int marked = 0;
    for( const Row &r : rows_ )
        if( !r.mark.isEmpty() ) ++marked;
    QStringList lines;
    lines << QStringLiteral( "open=%1" ).arg( closed_ ? 0 : 1 ) + QStringLiteral( "|title=" ) + windowTitle() +
                 QStringLiteral( "|summary=" ) + summary_ +
                 QStringLiteral( "|rows=%1|marked=%2" ).arg( rows_.size() ).arg( marked ) +
                 QStringLiteral( "|samples=" ) + samples_;
    // What the TABLE holds, read back from its items: a row the table lost
    // would be missing here too.
    for( int i = 0; i < table_->topLevelItemCount(); ++i ) {
        const QTreeWidgetItem *item = table_->topLevelItem( i );
        const Row &r = rows_.value( i );
        lines << ( r.key < 0 ? QStringLiteral( "-" ) : QString::number( r.key ) ) + QLatin1Char( '|' ) +
                     r.note + QLatin1Char( '|' ) + item->text( 1 ) + QLatin1Char( '|' ) + item->text( 2 ) +
                     QLatin1Char( '|' ) + item->text( 3 ) + QLatin1Char( '|' ) +
                     ( item->font( 0 ).bold() ? r.mark : QString() ) + QLatin1Char( '|' ) + item->text( 4 );
    }
    return lines.join( QLatin1Char( '\n' ) );
}
