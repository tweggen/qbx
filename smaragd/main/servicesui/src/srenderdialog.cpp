#include "app/servicesui/srenderdialog.h"

// MP3 export availability is asked through tw/render, which is an edge
// app/servicesui is allowed (check_layering.py). tw/sinks, where the writer
// actually lives, is NOT. (This file once hand-wrote its own
// `class MP3Writer { static bool isAvailable(); }` to get round that.)
//
// QBX-145 (2026-10-10): the question changed. MP3 used to be a dlopen'd
// libmp3lame, so availability meant "is the DLL beside the executable" -- and
// the writer's open() failed regardless, so MP3 never worked. It is written by
// libsndfile now, and availability is a property of the PROJECT: one or two
// channels and an MPEG sample rate (the render neither folds nor resamples),
// plus a libsndfile built with its MPEG encoder. mp3ExportAvailable() answers
// all three and says which one failed.
#include "tw/render/render_session.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QRadioButton>
#include <QButtonGroup>
#include <QSpinBox>
#include <QComboBox>
#include <QSlider>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QFileDialog>
#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QStandardPaths>

#include "app/model/sproject.h"
#include "app/model/sprojectprops.h"
#include "tw/core/twlog.h"
#include <cstdio>

SRenderDialog::SRenderDialog(SProject *project, QWidget *parent)
    : QDialog(parent), project_(project) {
    setWindowTitle("Render Project");
    setMinimumWidth(500);

    // Create main layout
    QVBoxLayout *mainLayout = new QVBoxLayout(this);

    // Format group
    createFormatGroup();
    mainLayout->addWidget(new QLabel("Format:"));
    QHBoxLayout *formatLayout = new QHBoxLayout();
    formatLayout->addWidget(wavRadio_);
    formatLayout->addWidget(oggRadio_);
    formatLayout->addWidget(mp3Radio_);
    formatLayout->addStretch();
    mainLayout->addLayout(formatLayout);

    mainLayout->addSpacing(12);

    // Quality group
    createQualityGroup();
    mainLayout->addWidget(new QLabel("Quality:"));

    QVBoxLayout *qualityLayout = new QVBoxLayout();
    qualityLayout->addWidget(new QLabel("WAV bit depth:"));
    qualityLayout->addWidget(wavBitDepthSpinBox_);
    qualityLayout->addWidget(new QLabel("OGG quality (0=low, 10=high):"));
    qualityLayout->addWidget(oggQualitySlider_);
    qualityLayout->addWidget(new QLabel("MP3 bitrate:"));
    qualityLayout->addWidget(mp3BitrateCombo_);
    qualityLayout->addStretch();
    mainLayout->addLayout(qualityLayout);
    mainLayout->addSpacing(8);

    mainLayout->addSpacing(12);

    // Channels (proposal 36 B8 decision 3): a READ-ONLY DISPLAY of the width
    // the file will have, never a control. See getRenderParams() for why.
    createChannelsRow();
    mainLayout->addWidget(new QLabel("Channels:"));
    mainLayout->addWidget(channelsLabel_);

    mainLayout->addSpacing(12);

    // Extent group
    createExtentGroup();
    mainLayout->addWidget(new QLabel("Render extent:"));
    QVBoxLayout *extentLayout = new QVBoxLayout();
    extentLayout->addWidget(entireProjectRadio_);
    extentLayout->addWidget(timeSelectionRadio_);
    mainLayout->addLayout(extentLayout);

    mainLayout->addSpacing(12);

    // Output file
    createOutputGroup();
    mainLayout->addWidget(new QLabel("Output file:"));
    QHBoxLayout *pathLayout = new QHBoxLayout();
    pathLayout->addWidget(outputPathLineEdit_);
    pathLayout->addWidget(browseButton_);
    mainLayout->addLayout(pathLayout);

    mainLayout->addSpacing(12);

    // Buttons
    QHBoxLayout *buttonLayout = new QHBoxLayout();
    buttonLayout->addStretch();
    buttonLayout->addWidget(renderButton_);
    buttonLayout->addWidget(cancelButton_);
    mainLayout->addLayout(buttonLayout);

    setLayout(mainLayout);

    // Connect signals
    connect(formatGroup_, QOverload<QAbstractButton *>::of(&QButtonGroup::buttonClicked), this,
            [this](QAbstractButton *) { this->onFormatChanged(0); });
    connect(browseButton_, &QPushButton::clicked, this, &SRenderDialog::onBrowseClicked);
    connect(outputPathLineEdit_, &QLineEdit::textChanged, this,
            &SRenderDialog::onOutputPathChanged);
    connect(renderButton_, &QPushButton::clicked, this, &SRenderDialog::accept);
    connect(cancelButton_, &QPushButton::clicked, this, &SRenderDialog::reject);

    // Set defaults
    wavRadio_->setChecked(true);
    timeSelectionRadio_->setChecked(true);
    // QBX-144: beside the project, named after it -- not the bare "render.wav"
    // this used to be, which resolved against the process's working directory.
    outputPathLineEdit_->setText(defaultOutputPath());
    onFormatChanged(0);

    // Time selection is available if project exists
    // (user can set markers at any time)
    if (!project) {
        timeSelectionRadio_->setEnabled(false);
    }
}

SRenderDialog::~SRenderDialog() {}

void SRenderDialog::createFormatGroup() {
    formatGroup_ = new QButtonGroup(this);

    wavRadio_ = new QRadioButton("WAV (PCM 16-bit)");
    oggRadio_ = new QRadioButton("OGG Vorbis");
    mp3Radio_ = new QRadioButton("MP3");
    // Names, not labels, are what render_dialog_mp3_test finds them by
    // (QBX-153): a label is free to change, these are not.
    wavRadio_->setObjectName("formatWav");
    oggRadio_->setObjectName("formatOgg");
    mp3Radio_->setObjectName("formatMp3");

    formatGroup_->addButton(wavRadio_, 0);
    formatGroup_->addButton(oggRadio_, 1);
    formatGroup_->addButton(mp3Radio_, 2);

    // MP3 is only offered when THIS project can be written as MP3; the
    // tooltip says why not (QBX-145).
    QString why;
    if (!mp3Available(&why)) {
        mp3Radio_->setEnabled(false);
        mp3Radio_->setToolTip(why);
    }
}

// The project's rate and width, as the render will use them. The width is the
// project's own (B8 decision 3, see getRenderParams()): a project wider than
// two channels is not MP3-exportable, and the dialog does NOT offer to fold it
// to stereo to make it so -- that is the override decision 3 declines.
bool SRenderDialog::mp3Available(QString *why) const {
    const std::uint32_t rate = project_ ? (std::uint32_t) project_->getSRate() : 48000u;
    const std::uint32_t channels = project_ ? (std::uint32_t) project_->channels() : 2u;
    std::string reason;
    if (audio::mp3ExportAvailable(rate, channels, &reason)) {
        return true;
    }
    if (why) {
        *why = QString( "MP3 is not available for this project: %1" )
                   .arg( QString::fromStdString( reason ) );
    }
    return false;
}

void SRenderDialog::createQualityGroup() {
    // WAV: bit depth
    wavBitDepthSpinBox_ = new QSpinBox();
    wavBitDepthSpinBox_->setMinimum(16);
    wavBitDepthSpinBox_->setMaximum(32);
    wavBitDepthSpinBox_->setSingleStep(8);
    wavBitDepthSpinBox_->setValue(16);
    wavBitDepthSpinBox_->setSuffix(" bits");

    // OGG: quality slider
    oggQualitySlider_ = new QSlider(Qt::Horizontal);
    oggQualitySlider_->setMinimum(0);
    oggQualitySlider_->setMaximum(10);
    oggQualitySlider_->setValue(6);
    oggQualitySlider_->setTickPosition(QSlider::TicksBelow);
    oggQualitySlider_->setTickInterval(1);

    // MP3: bitrate. A fixed list, not a spin box (QBX-154): the spin box ran
    // 128..320 in steps of 16, so it offered 144, 176, 208, 240, 272, 288 and
    // 304 kbps, none of which MPEG-1 Layer III has. LAME snapped them to a
    // neighbour in silence and the file's bitrate was not the one chosen.
    // These are the Layer III rates within the writer's 128..320 clamp
    // (SndfileWriter::mp3KbpsForQuality, unchanged). The combo is not
    // editable, so no other number can be typed in. The kbps rides on each
    // item as its data; the text is only a label.
    mp3BitrateCombo_ = new QComboBox();
    // Found by this name, not by its label (render_dialog_mp3_test).
    mp3BitrateCombo_->setObjectName("mp3Bitrate");
    mp3BitrateCombo_->setEditable(false);
    static const int kMp3Kbps[] = { 128, 160, 192, 224, 256, 320 };
    for (int kbps : kMp3Kbps) {
        mp3BitrateCombo_->addItem(QString("%1 kbps").arg(kbps), kbps);
    }
    mp3BitrateCombo_->setCurrentIndex(mp3BitrateCombo_->findData(192));
}

// Proposal 36 B8 decision 3 — the render dialog DISPLAYS the project's channel
// count; it does not override it. The reasoning is in getRenderParams().
void SRenderDialog::createChannelsRow() {
    const int n = project_ ? project_->channels() : 0;
    static const char *kNames[] = { "", "mono", "stereo", "", "4 channels",
                                    "", "6 channels", "", "8 channels" };
    const QString name = ( n >= 1 && n <= 8 && *kNames[n] )
                             ? QString( " (%1)" ).arg( kNames[n] )
                             : QString();
    channelsLabel_ = new QLabel(
        n > 0 ? QString( "%1%2 — from the project" ).arg( n ).arg( name )
              : QString( "from the project" ) );
    channelsLabel_->setToolTip(
        "The rendered file has the project's channel count. There is no\n"
        "per-render override: reducing 6 channels to 2 needs channel roles and\n"
        "a fold law, which this release does not have — the monitor path's\n"
        "\"first two channels\" rule is a listening compromise, not something to\n"
        "silently apply to a delivered file.\n"
        "Change the width with the set-project-channels action." );
}

void SRenderDialog::createExtentGroup() {
    extentGroup_ = new QButtonGroup(this);

    entireProjectRadio_ = new QRadioButton("Entire project");
    timeSelectionRadio_ = new QRadioButton("Time selection");

    extentGroup_->addButton(entireProjectRadio_, 0);
    extentGroup_->addButton(timeSelectionRadio_, 1);
}

void SRenderDialog::createOutputGroup() {
    outputPathLineEdit_ = new QLineEdit();
    outputPathLineEdit_->setPlaceholderText("Output file path...");

    browseButton_ = new QPushButton("Browse...");
    browseButton_->setMaximumWidth(100);

    renderButton_ = new QPushButton("Render");
    cancelButton_ = new QPushButton("Cancel");
}

void SRenderDialog::onFormatChanged(int id) {
    updateQualityUI();
    syncPathExtension();
}

QString SRenderDialog::extensionForSelectedFormat() const {
    if (oggRadio_->isChecked()) {
        return "ogg";
    } else if (mp3Radio_->isChecked()) {
        return "mp3";
    }
    return "wav";
}

void SRenderDialog::syncPathExtension() {
    const QString path = outputPathLineEdit_->text();
    if (path.isEmpty()) {
        return;  // nothing to sync; empty-path guard applies at render time
    }

    const QString ext = extensionForSelectedFormat();
    const QFileInfo info(path);
    const QString suffix = info.suffix().toLower();

    // Only replace a suffix that is one of our known audio extensions, or
    // append when there is none — never clobber a suffix the user chose on
    // purpose.
    if (!suffix.isEmpty() && suffix != "wav" && suffix != "ogg" &&
        suffix != "mp3") {
        return;
    }
    if (suffix == ext) {
        return;  // already correct
    }

    QString newPath = info.completeBaseName() + "." + ext;
    const QString dir = info.path();
    if (!dir.isEmpty() && dir != ".") {
        newPath = QDir(dir).filePath(newPath);
    }
    outputPathLineEdit_->setText(newPath);
}

void SRenderDialog::updateQualityUI() {
    wavBitDepthSpinBox_->setVisible(wavRadio_->isChecked());
    oggQualitySlider_->setVisible(oggRadio_->isChecked());
    mp3BitrateCombo_->setVisible(mp3Radio_->isChecked());
}

void SRenderDialog::onBrowseClicked() {
    const QString ext = extensionForSelectedFormat();
    const QString filter =
        QString("%1 Files (*.%2);;All Files (*)").arg(ext.toUpper(), ext);

    // QBX-144: open where the line edit points, with its name preselected.
    QString fileName = QFileDialog::getSaveFileName(
        this, "Save Audio File", resolvedOutputPath(), filter);
    if (!fileName.isEmpty()) {
        outputPathLineEdit_->setText(fileName);
    }
}

// The directory a relative output path is relative to, and the default
// output's directory: the project's own, or -- untitled, or no project --
// Documents, the fallback SAudioRecorder and SMainWindow::defaultProjectDir()
// use. Never the process's working directory.
QString SRenderDialog::outputBaseDir() const {
    const QString dir = project_ ? project_->projectDir() : QString();
    if (!dir.isEmpty()) {
        return dir;
    }
    return QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
}

QString SRenderDialog::defaultOutputPath() const {
    const QString pf = project_ ? project_->projectFilePath() : QString();
    QString base = pf.isEmpty() ? QString() : QFileInfo(pf).completeBaseName();
    if (base.isEmpty()) {
        base = QStringLiteral("render");
    }
    return QDir(outputBaseDir()).filePath(base + "." + extensionForSelectedFormat());
}

QString SRenderDialog::resolvedOutputPath() const {
    const QString text = outputPathLineEdit_->text();
    if (text.isEmpty()) {
        return QString();  // the empty-path guard applies at render time
    }
    if (QDir::isAbsolutePath(text)) {
        return QDir::cleanPath(text);
    }
    return QDir::cleanPath(QDir(outputBaseDir()).absoluteFilePath(text));
}

void SRenderDialog::onOutputPathChanged() {
    renderButton_->setEnabled(!outputPathLineEdit_->text().isEmpty());
}

bool SRenderDialog::validateInputs() {
    if (outputPathLineEdit_->text().isEmpty()) {
        QMessageBox::warning(this, "Error", "Please specify an output file.");
        return false;
    }

    QString why;
    if (mp3Radio_->isChecked() && !mp3Available(&why)) {
        QMessageBox::warning(this, "Error", why);
        return false;
    }

    return true;
}

audio::RenderParams SRenderDialog::getRenderParams() const {
    audio::RenderParams params;

    // Channels come from the PROJECT, not from this dialog. B8 exposed the
    // number (createChannelsRow) and DELIBERATELY exposed it read-only —
    // decision 3 of the milestone, recorded here because "display or override"
    // is exactly the kind of thing that must not be discovered after the fact:
    //
    //   * An override is a real feature with real semantics, and the semantics
    //     are the part that does not exist. Rendering a 6-channel project to 2
    //     needs channel roles (L/R/C/LFE/Ls/Rs) and a fold law, which proposal
    //     36 §8 names as a non-goal.
    //   * The obvious candidate reduction — the device rule, "the first two
    //     channels, the rest dropped" — is defensible for MONITORING, where the
    //     user still has the full render, and indefensible for a delivered
    //     FILE, where it silently throws four channels away.
    //   * An override upward would have to invent channels the graph never
    //     produced.
    //
    // So the width has ONE authority, the project, and RenderParams::channels
    // keeps meaning exactly what B5 built: a number, or 0 for "ask the graph"
    // when there is no project.
    params.channels = project_ ? project_->channels() : 0;

    // Format
    if (wavRadio_->isChecked()) {
        params.format = audio::AudioFormat::WAV;
        params.quality = wavBitDepthSpinBox_->value();
    } else if (oggRadio_->isChecked()) {
        params.format = audio::AudioFormat::OGG;
        params.quality = oggQualitySlider_->value();
    } else if (mp3Radio_->isChecked()) {
        params.format = audio::AudioFormat::MP3;
        params.quality = mp3BitrateCombo_->currentData().toInt();
    }

    // Extent
    if (timeSelectionRadio_->isChecked() && project_) {
        params.extent = audio::RenderParams::Extent::TimeSelection;
        SProject::TimeRange selection = project_->getTimeSelection();
        params.startTimeSec = selection.startSeconds;
        params.endTimeSec = selection.endSeconds;

        // Debug: Log what range is being used
        bool rangeValid = project_->prop(SProjectProps::RangeValid, false).toBool();
        qulonglong rangeStart = project_->prop(SProjectProps::RangeStart, 0).toULongLong();
        qulonglong rangeEnd = project_->prop(SProjectProps::RangeEnd, 0).toULongLong();
        TW_LOGD( "ui.services", "[SRenderDialog] TimeSelection: RangeValid=%d, RangeStart=%llu samples, RangeEnd=%llu samples",
                rangeValid, rangeStart, rangeEnd );
        TW_LOGD( "ui.services", "[SRenderDialog] Converted: startTimeSec=%.6f, endTimeSec=%.6f",
                params.startTimeSec, params.endTimeSec );
    } else {
        params.extent = audio::RenderParams::Extent::EntireProject;
        params.startTimeSec = 0.0;
        // No project ⇒ nothing to render (0), not a minute of silence: the old
        // 60.0 here was the second copy of SProject::getDurationSeconds()'s
        // hardcoded constant.
        params.endTimeSec = project_ ? project_->getDurationSeconds() : 0.0;
        TW_LOGD( "ui.services", "[SRenderDialog] EntireProject: startTimeSec=%.6f, endTimeSec=%.6f",
                params.startTimeSec, params.endTimeSec );
    }

    // Output path
    // Output path: always absolute (QBX-144). A relative entry is relative to
    // the project's directory, never to the process's working directory. UTF-8;
    // the writers widen it on Windows.
    const QString resolved = resolvedOutputPath();
    params.outputPath = resolved.toStdString();
    TW_LOGD( "ui.services", "[SRenderDialog] outputPath=%s", params.outputPath.c_str() );

    return params;
}

int SRenderDialog::exec() {
    // Enable render button if output path is not empty
    renderButton_->setEnabled(!outputPathLineEdit_->text().isEmpty());
    return QDialog::exec();
}
