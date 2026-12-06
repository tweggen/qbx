#include "app/shell/sunusedrecordingsview.h"

#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

#include "app/model/sobjectpath.h"
#include "app/model/sproject.h"
#include "app/model/srecordingfiles.h"
#include "app/model/sunusedfiles.h"
#include "app/shell/sapplication.h"
#include "app/shell/saudiorecorder.h"

SUnusedRecordingsView::SUnusedRecordingsView( QWidget *parent )
    : QWidget( parent )
{
    QVBoxLayout *root = new QVBoxLayout( this );

    summary_ = new QLabel( this );
    summary_->setObjectName( QStringLiteral( "unusedRecordingsSummary" ) );
    summary_->setWordWrap( true );
    root->addWidget( summary_ );

    list_ = new QListWidget( this );
    list_->setObjectName( QStringLiteral( "unusedRecordingsList" ) );
    list_->setSelectionMode( QAbstractItemView::NoSelection );
    // READ-ONLY (see the header): the list is §6.3's scan without the removal,
    // and the removal is `cleanup-takes`. Nothing here acts on a row.
    list_->setToolTip(
        tr( "Recordings this project does not play, and files in the "
            "project's media folder nothing in it uses (an undone import "
            "leaves its copies there). Everything is still on disk; nothing "
            "here is deleted. Clean up takes... below, or Edit > Clean up "
            "takes..., removes unused takes; media folder files are only "
            "listed." ) );
    root->addWidget( list_, 1 );

    refresh_ = new QPushButton( tr( "Refresh" ), this );
    refresh_->setObjectName( QStringLiteral( "unusedRecordingsRefresh" ) );
    // THE BUTTON REMOVES NOTHING (see the header): it asks, and the shell runs
    // the one gesture the Edit menu runs. The ellipsis is the promise that a
    // confirmation comes first, and it is kept.
    cleanup_ = new QPushButton( tr( "Clean up takes..." ), this );
    cleanup_->setObjectName( QStringLiteral( "unusedRecordingsCleanup" ) );
    cleanup_->setToolTip(
        tr( "Removes the takes nothing plays and nothing comps, after asking. "
            "Moving the recording files themselves to the trash is a separate "
            "choice in that dialog, and is off by default." ) );
    QHBoxLayout *row = new QHBoxLayout;
    row->addWidget( cleanup_ );
    row->addStretch( 1 );
    row->addWidget( refresh_ );
    root->addLayout( row );
    connect( refresh_, &QPushButton::clicked,
             this, &SUnusedRecordingsView::refresh );
    connect( cleanup_, &QPushButton::clicked,
             this, &SUnusedRecordingsView::cleanupRequested );

    refresh();
}

void SUnusedRecordingsView::refresh()
{
    if( !list_ ) return;
    list_->clear();

    // THE SCAN IS ASKED FRESH, every time. It is a question about the project
    // as it stands -- an undo that puts a take back takes its file off this
    // list -- so a cached answer would be wrong as soon as the user edited.
    // ONE CALL for both groups (QBX-374): sunusedfiles::scan() is the
    // recording scan and the media-folder scan with a file listed once.
    SProject *project = SApplication::app().getCurrentProject();
    const sunusedfiles::Groups groups = sunusedfiles::scan( project );
    recordings_ = (int) groups.recordings.size();
    media_      = (int) groups.media.size();

    // A HEADING per group, and only for a group with rows: an empty group
    // says nothing (the summary line counts both). Headings are not entries:
    // they carry no flags a user could act on.
    auto heading = [this]( const QString &text ) {
        QListWidgetItem *it = new QListWidgetItem( text, list_ );
        QFont f = it->font();
        f.setBold( true );
        it->setFont( f );
        it->setFlags( Qt::NoItemFlags );
    };
    auto row = [this, project]( const srecfiles::Orphan &o ) {
        const QString shown = o.path.isEmpty()
                                  ? tr( "(unnamed)" )
                                  : sunusedfiles::shownName( project, o.path );
        list_->addItem( QStringLiteral( "%1 — %2" ).arg( shown ).arg( o.why ) );
    };

    const int nRec = recordings_ + (int) sessionSkipped_.size();
    if( nRec > 0 ) {
        heading( tr( "Recordings" ) );
        for( const srecfiles::Orphan &o : groups.recordings ) row( o );
        // The session's losses come after the scan, because they are the
        // ones the user is most likely to be looking for right now.
        for( const QString &s : sessionSkipped_ ) list_->addItem( s );
    }
    if( media_ > 0 ) {
        heading( tr( "Media folder" ) );
        for( const srecfiles::Orphan &o : groups.media ) row( o );
    }

    if( nRec == 0 && media_ == 0 )
        summary_->setText( tr( "Nothing unused. Every recording this project "
                               "holds is played by a clip, and everything in "
                               "its media folder is used." ) );
    else if( media_ == 0 )
        summary_->setText( tr( "%n recording(s) this project does not play. "
                               "The audio is still on disk.", "", nRec ) );
    else if( nRec == 0 )
        summary_->setText( tr( "%n file(s) in the project's media folder "
                               "nothing uses. They are still on disk.", "",
                               media_ ) );
    else
        summary_->setText( tr( "%1 recording(s) this project does not play, "
                               "and %2 file(s) in its media folder nothing "
                               "uses. Everything is still on disk." )
                               .arg( nRec ).arg( media_ ) );
}

QString SUnusedRecordingsView::describe() const
{
    QStringList parts;
    parts << QStringLiteral( "recordings=%1" ).arg( recordings_ )
          << QStringLiteral( "media=%1" ).arg( media_ )
          << QStringLiteral( "skipped=%1" ).arg( sessionSkipped_.size() );
    if( list_ )
        for( int i = 0; i < list_->count(); ++i )
            parts << QStringLiteral( "row%1=%2" ).arg( i ).arg( list_->item( i )->text() );
    return parts.join( QLatin1Char( '|' ) );
}

void SUnusedRecordingsView::onRecordingLanesSkipped( int count,
                                                     const QString &firstWhy )
{
    // THE SIGNAL'S ARGUMENTS ARE NOT ENOUGH, and that is not a flaw in the
    // signal: a status-bar line wants a count and one reason, while this dock
    // wants every lane with its own. So the full list comes off the recorder
    // at the moment it is reported -- which is also the only moment it is
    // valid, because `skippedLanes()` is reset at the start of every pass.
    SAudioRecorder *rec = SApplication::app().audioRecorder();
    if( !rec ) {
        if( count > 0 )
            sessionSkipped_.append(
                tr( "%n track(s) did not take a recording — %1", "", count )
                    .arg( firstWhy ) );
        refresh();
        return;
    }
    for( const SAudioRecorder::SkippedLane &sl : rec->skippedLanes() ) {
        const QString file = sl.file.isEmpty()
                                 ? tr( "(no file)" )
                                 : QFileInfo( sl.file ).fileName();
        sessionSkipped_.append(
            QStringLiteral( "%1 — %2 (%3)" )
                .arg( file )
                .arg( sl.why )
                .arg( ( sl.root.isEmpty() ? QString()
                                          : sl.root + QLatin1Char( ':' ) )
                      + strackpath::pathToString( sl.path ) ) );
    }
    refresh();
}
