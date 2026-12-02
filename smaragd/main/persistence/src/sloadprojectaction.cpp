#include "app/persistence/sloadprojectaction.h"
#include "app/model/sproject.h"
#include "app/actions/sactionregistry.h"
#include "app/persistence/sprojectloader.h"
#include <QDomElement>

SLoadProjectAction::SLoadProjectAction(const QString &path)
    : path_(path)
{
}

SApplyResult SLoadProjectAction::apply(SProject *project)
{
    if (!project || path_.isEmpty()) {
        return {false, nullptr};
    }

    // THE LOADER IS SCOPED so it is DESTROYED before the post-load passes run.
    // Its `objectDict_` holds one temporary handle `SLink` per loaded object —
    // loading scaffolding, released only in `~SProjectLoader` — so while it is
    // alive EVERY object carries one phantom reference. A pass that reasons
    // about reference counts (proposal 42 M4's take-column normalisation
    // decides from them whether a collapsed wrapper can be deleted) reads
    // every count one too high, and measured exactly that: a wrapper it had
    // just unlinked still reported 1 reference and survived into the saved
    // file, still holding the column it was supposed to have released.
    bool built = false;
    {
        SProjectLoader loader(*project, path_);
        if (!loader.wasLoaded()) {
            return {false, nullptr};
        }

        // Anchor for the external file references inside the document: they are
        // stored relative to the project file (SFilePathRef), so this has to be set
        // BEFORE createObjects() resolves the first <SPlainWave filename='...'>.
        project->setProjectFilePath(path_);

        // Open the load window. Two things hang off it: a sample that will not load
        // records itself as a MISSING placeholder instead of raising its own modal
        // dialog (SProject::missingFiles, SPlainWave::setMissingWave), and the set
        // is cleared here so what the caller reads afterwards describes THIS load.
        project->beginLoad();

        // Suppress invalidation during project load to avoid deadlock.
        // All captures are empty on construction anyway, and worker threads
        // would race with the UI thread still deserializing objects.
        // When enableInvalidation() is called, worker threads will begin
        // recomputing all loaded cuts.
        // A load REPLACES the project, but it loads INTO this same SProject
        // object, so anything held in a by-name registry rather than in the object
        // tree has to be dropped explicitly or it is inherited by the document
        // being opened (proposal 09 M1).
        project->clearArrangements();
        // ...and the asset names, for the same reason (QBX-266).
        project->clearAssets();
        // ...and the previous document's orphans (QBX-314): the project pins
        // every unplaced clip a load finds, and a pin it kept from the
        // document being replaced would carry that document's orphan into
        // this one, and into its next save.
        project->clearLoadedOrphans();

        // ...and the capture files the closing document's recorder wrote
        // (QBX-315): they are not this document's unused recordings.
        project->forgetCaptureFiles();

        // ...and the PROPERTIES (QBX-169, the author's decision of
        // 2026-12-02): back to SProjectProps::defaults(), which is exactly
        // what File -> Open's `new SProject()` starts from, BEFORE
        // createObjects() reads the file's keys over them. The file's keys are
        // merged in per key (SProject::readPreChildrenAttributes), so without
        // this every key the file is silent about kept the PREVIOUS
        // document's value: a recordMode or autoFadeMs nobody saved, a grid
        // switched off in another project, an arrangement restore plan for a
        // root of the same name. Nothing is re-seeded afterwards, because
        // File -> Open seeds nothing (the record-mode and auto-fade seeds run
        // only where a project is born with no file behind it), and the view
        // state the arranger keeps in properties is re-read by the editor
        // the loaded() rebind below builds.
        project->resetPropertiesToDefaults();

        project->disableInvalidation();

        built = ( loader.createObjects(*project) == 0 );
    }

    if (!built) {
        // A failed load leaves a HALF-BUILT object graph that the caller is
        // about to discard (SMainWindow::openProjectFile marks it partial and
        // deleteLater()s it). Resuming background revalidation on it first
        // handed the worker pool raw pointers into objects that ~QObject was
        // about to free — the observed symptom was a crash on the SECOND open
        // attempt, with the first attempt's last log line a preview recompute.
        // pauseRevalidation() blocks until in-flight jobs drain, so quiesce
        // BEFORE balancing the suppression counter.
        project->pauseRevalidation();
        project->enableInvalidation();  // keep the counter balanced even on error
        project->endLoad();
        return {false, nullptr};
    }

    // NORMALISATION, before invalidation resumes: a pass is finishing the
    // LOAD, so it runs while the workers are still quiesced and while nothing
    // it touches can be demanded. Registered by the slice that owns the shape
    // (proposal 42 M4 registers the take-column one from `objects/cut`).
    SProjectLoader::runPostLoadPasses( *project );

    // Loading complete: re-enable invalidation and trigger revalidation pass.
    project->endLoad();
    project->enableInvalidation();

    // Tell whoever shows the project that the document under it was replaced
    // (QBX-316): the window rebinds an arranger it built for the previous
    // root. The File -> Open path has no arranger at this point and ignores it.
    project->notifyLoaded();

    // Not undoable: loading replaces the whole project; callers manage the swap.
    return {true, nullptr};
}

void SLoadProjectAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("path", path_);
}

bool SLoadProjectAction::readXml(const QDomElement &elem, int /*version*/)
{
    path_ = elem.attribute("path", "");
    return true;
}

static const bool s_reg_loadproject = (
    SActionRegistry::instance().registerType(
        QStringLiteral("load-project"),
        []{ return new SLoadProjectAction; }
    ), true
);
