#include "app/testkit/scloseprojectaction.h"
#include "app/shell/srecordmodeseed.h"
#include "app/shell/sautofadeseed.h"
#include "app/model/srangeseed.h"

#include <QCoreApplication>
#include <QDomElement>
#include <QMetaObject>
#include <QPointer>
#include <QUndoStack>

#include "app/actions/sactionhistory.h"
#include "app/actions/sactionregistry.h"
#include "app/model/sproject.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/shell/sapplication.h"
#include "tw/core/twlog.h"

SApplyResult SCloseProjectAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };

    // See the header: drain_() still holds `project` when this returns, so
    // the swap runs on the next turn of the event loop, not here.
    QPointer<SProject> old( project );
    QMetaObject::invokeMethod( QCoreApplication::instance(), [old]() {
        SApplication &app = SApplication::app();
        if( !old || app.getCurrentProject() != old.data() ) return;

        // What SMainWindow::closeProject() does first: nothing that is still
        // writing into the project - a count-in, a take, the transport - may
        // outlive it.
        app.cancelRecordPreamble();
        if( app.isRecordingActive() ) app.stopRecording();
        if( app.isPlaying() ) app.setPlaybackRunning( false );

        const QString baseDir = old->sampleBaseDir();
        app.setCurrentProject( nullptr );
        app.rewireSpeaker();
        if( SActionHistory *history = app.actionHistory() )
            history->undoStack()->clear();
        delete old.data();

        // A fresh project, exactly as SActionRunner::run() builds the first.
        SProject *fresh = new SProject();
        // The same seed fileNew() applies, and the reason this verb can gate
        // it: close-project builds its replacement through the REAL
        // new-project path, with no GUI (plan 53 §5.2).
        srecmodeseed::seedInto( fresh );
        // ...and the auto-fade seed, for the same reason: this verb's whole
        // point is that it builds its replacement through the REAL new-project
        // path (plan 53 §5.2), so every seed fileNew applies has to be here.
        sautofadeseed::seedInto( fresh );
        // ...and the stored bars 5-9 range (QBX-350), fileNew's third seed.
        srangeseed::seedInto( fresh );
        fresh->setSampleBaseDir( baseDir );
        fresh->setRootComponent( new SStdMixer( fresh ) );
        app.setCurrentProject( fresh );
        app.rewireSpeaker();
        TW_LOGI( "ui.testkit", "[CLOSE-PROJECT] closed the project, opened a fresh one" );
    }, Qt::QueuedConnection );
    return { true, nullptr };
}

void SCloseProjectAction::writeXml( QDomElement & ) const
{
}

bool SCloseProjectAction::readXml( const QDomElement &, int )
{
    return true;
}

static const bool s_reg_close_project = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "close-project" ),
        []{ return new SCloseProjectAction; } ), true );
