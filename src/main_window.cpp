#include "main_window.h"
#include "texture_editor.h"
#include "file_browser.h"
#include "forkparticle/psb/psb_writer.h"
#include "forkparticle/effect/effect_reader.h"
#include "forkparticle/effect/effect_writer.h"

#include <QMenuBar>
#include <QStatusBar>
#include <QToolBar>
#include <QDockWidget>
#include <QFileDialog>
#include <QMessageBox>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QSettings>
#include <QHeaderView>
#include <QColor>
#include <QColorDialog>
#include <QInputDialog>
#include <QBrush>
#include <QSlider>
#include <QCheckBox>
#include <QCloseEvent>

namespace psb_editor {

// *EBLENDMODE. Names 0-4 are MediaFX's (its combo box, FUN_004636d0); 5 and 6 are not in
// MediaFX's list. The second part is what LU renders: the value picks one of five render
// batches (sub_01092380), each with its own alpha property (sub_010c7a80).
static const char* blendModeName(int32_t mode) {
    switch (mode) {
        case 0: return "Normal: alpha blend";
        case 1: return "Emissive: additive ONE/ONE";
        case 2: return "Subtractive: LU draws alpha blend";
        case 3: return "Monochromatic Light Map: LU draws alpha blend";
        case 4: return "Color Light Map: alpha blend, alpha test, z-write";
        case 5: return "Mode 5: LU draws alpha blend";
        case 6: return "Mode 6: additive SRCALPHA/ONE";
        default: return "Unknown: LU draws alpha blend";
    }
}

// Animation track flag bits (frkPAnmProcess 0x007cef70): which fields are interpolated.
static QString trackFlagNames(uint32_t f) {
    static const std::pair<uint32_t, const char*> bits[] = {
        {0x1, "loop"}, {0x100, "cone radius"}, {0x200, "gravity"}, {0x400, "shape"},
        {0x800, "emission rate"}, {0x1000, "life"}, {0x2000, "spin"}, {0x4000, "drag"},
        {0x8000, "max particles"}, {0x10000, "rotation"}, {0x20000, "scale"}, {0x40000, "tint"},
    };
    QStringList out;
    for (const auto& [bit, name] : bits)
        if (f & bit) out << name;
    if ((f & 0xffff00) == 0) out << "stepped (no interpolation)";
    return out.join(", ");
}

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
{
    setWindowTitle("PSB Particle Editor");
    resize(900, 700);

    // GL particle renderer as central widget
    glWidget_ = new ParticleGLWidget(this);
    setCentralWidget(glWidget_);
    connect(glWidget_, &ParticleGLWidget::textureProblem, this,
            [this](const QString& message) { statusBar()->showMessage(message, 15000); });

    // Property tree as dock
    auto* treeDock = new QDockWidget("Properties", this);
    treeDock->setObjectName("PsbProperties");
    tree_ = new QTreeWidget;
    tree_->setHeaderLabels({"Property", "Value"});
    tree_->setAlternatingRowColors(true);
    tree_->header()->setSectionResizeMode(QHeaderView::Interactive);
    tree_->setColumnWidth(0, 220);
    tree_->header()->setStretchLastSection(true);
    treeDock->setWidget(tree_);
    addDockWidget(Qt::RightDockWidgetArea, treeDock);

    // Undo stack
    undoStack_ = new QUndoStack(this);
    connect(undoStack_, &QUndoStack::cleanChanged, this, [this](bool clean) { setWindowModified(!clean); });

    // Menu
    auto* fileMenu = menuBar()->addMenu("&File");
    fileMenu->addAction("&Open...", QKeySequence::Open,
                        this, &MainWindow::onFileOpen);
    fileMenu->addAction("&Save", QKeySequence::Save,
                        this, &MainWindow::onSave);
    fileMenu->addAction("Save &As...", QKeySequence("Ctrl+Shift+S"),
                        this, &MainWindow::onSaveAs);
    fileMenu->addSeparator();
    exportAction_ = fileMenu->addAction("&Export Game Files...", this, &MainWindow::onExportGameFiles);
    exportAction_->setToolTip("Write the .txt and .psb files the game needs for this project");
    extractAction_ = fileMenu->addAction("E&xtract Package...", this, &MainWindow::onExtractPackage);
    extractAction_->setToolTip("Write the project, models and textures of this package as separate files");
    fileMenu->addSeparator();
    fileMenu->addAction("Set Client &Root...", QKeySequence("Ctrl+Shift+R"),
                        this, &MainWindow::onSetClientRoot);
    fileMenu->addSeparator();
    fileMenu->addAction("&Quit", QKeySequence::Quit,
                        this, &QMainWindow::close);

    auto* editMenu = menuBar()->addMenu("&Edit");
    auto* undoAction = undoStack_->createUndoAction(this, "&Undo");
    undoAction->setShortcut(QKeySequence::Undo);
    editMenu->addAction(undoAction);
    auto* redoAction = undoStack_->createRedoAction(this, "&Redo");
    redoAction->setShortcut(QKeySequence("Ctrl+Shift+Z"));
    editMenu->addAction(redoAction);

    editMenu->addSeparator();
    editMenu->addAction("Edit &Textures...", QKeySequence("Ctrl+T"),
                        this, &MainWindow::onEditTextures);
    editMenu->addSeparator();
    editMenu->addAction("Add &Keyframe", this, &MainWindow::onAddKeyframe);
    editMenu->addAction("Remove Last Keyframe", this, &MainWindow::onRemoveKeyframe);
    editMenu->addSeparator();
    editMenu->addAction("Add Emitter to Effect", this, &MainWindow::onAddEmitter);
    editMenu->addAction("Remove Last Emitter", this, &MainWindow::onRemoveEmitter);

    auto* viewMenu = menuBar()->addMenu("&Playback");
    viewMenu->addAction("&Play/Pause", QKeySequence(Qt::Key_Space),
                        this, &MainWindow::onTogglePlay);
    viewMenu->addAction("&Restart", QKeySequence("Ctrl+R"),
                        this, &MainWindow::onRestart);
    showHiddenAction_ = viewMenu->addAction("Show &Hidden Emitters");
    showHiddenAction_->setCheckable(true);
    showHiddenAction_->setToolTip("Also play the emitters that are switched off in a project");
    connect(showHiddenAction_, &QAction::toggled, this, [this] { preview(false); });

    // Playback toolbar
    auto* toolbar = addToolBar("Playback");
    toolbar->setObjectName("PlaybackToolbar");

    toolbar->addWidget(new QLabel(" Speed: "));
    auto* speedSlider = new QSlider(Qt::Horizontal);
    speedSlider->setRange(1, 100);
    speedSlider->setValue(10);
    speedSlider->setFixedWidth(120);
    toolbar->addWidget(speedSlider);
    speedLabel_ = new QLabel(" 1.0x ");
    toolbar->addWidget(speedLabel_);

    toolbar->addSeparator();

    toolbar->addWidget(new QLabel(" Emission: "));
    auto* emitSlider = new QSlider(Qt::Horizontal);
    emitSlider->setRange(1, 200);
    emitSlider->setValue(10);
    emitSlider->setFixedWidth(120);
    toolbar->addWidget(emitSlider);
    emitLabel_ = new QLabel(" 1.0x ");
    toolbar->addWidget(emitLabel_);

    connect(speedSlider, &QSlider::valueChanged, [this](int val) {
        float speed = val / 10.0f;
        glWidget_->setPlaybackSpeed(speed);
        speedLabel_->setText(QString(" %1x ").arg(static_cast<double>(speed), 0, 'f', 1));
    });
    connect(emitSlider, &QSlider::valueChanged, [this](int val) {
        float scale = val / 10.0f;
        glWidget_->setEmissionScale(scale);
        emitLabel_->setText(QString(" %1x ").arg(static_cast<double>(scale), 0, 'f', 1));
    });

    toolbar->addSeparator();

    auto* loopCheck = new QCheckBox("Force Loop");
    loopCheck->setChecked(true);
    loopCheck->setToolTip("Restart emitters when their animation track ends, even without LOOP.\n"
                          "Off: as in the game, an emitter without LOOP disappears then.");
    toolbar->addWidget(loopCheck);
    connect(loopCheck, &QCheckBox::toggled, [this](bool checked) {
        glWidget_->setForceLoop(checked);
    });

    auto* gridCheck = new QCheckBox("Grid");
    gridCheck->setChecked(true);
    toolbar->addWidget(gridCheck);
    connect(gridCheck, &QCheckBox::toggled, [this](bool checked) {
        glWidget_->setShowGrid(checked);
    });

    toolbar->addSeparator();

    auto* motionCheck = new QCheckBox("Emitter Motion");
    motionCheck->setChecked(false);
    motionCheck->setToolTip("Preview emitter movement (orbit + bob) to test ROT/MT/Trail flags");
    toolbar->addWidget(motionCheck);
    connect(motionCheck, &QCheckBox::toggled, [this](bool checked) {
        glWidget_->setEmitterMotion(checked);
    });

    // Help menu
    auto* helpMenu = menuBar()->addMenu("&Help");
    helpMenu->addAction("&Controls", [this]() {
        QMessageBox::information(this, "Controls",
            "Camera Controls:\n"
            "  Left drag: Orbit\n"
            "  Middle drag: Pan\n"
            "  Right drag: Zoom\n"
            "  Scroll wheel: Zoom\n\n"
            "Shortcuts:\n"
            "  Ctrl+O: Open an emitter, effect, project or package\n"
            "  Ctrl+S: Save\n"
            "  Ctrl+T: Edit Textures\n"
            "  Ctrl+R: Restart\n"
            "  Space: Play/Pause\n"
            "  Ctrl+Z / Ctrl+Shift+Z: Undo/Redo\n\n"
            "Toolbar Toggles:\n"
            "  Force Loop: Restart emitters when their animation\n"
            "    track ends, even without LOOP\n"
            "  Grid: Show/hide ground grid and axes\n"
            "  Emitter Motion: Preview particles on a moving\n"
            "    emitter (orbit + bob) to test ROT/MT/Trail");
    });

    // Tree edit signals
    connect(tree_, &QTreeWidget::itemChanged, this, &MainWindow::onTreeItemChanged);
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, &MainWindow::onTreeItemDoubleClicked);

    // Status
    statusLabel_ = new QLabel("No file loaded");
    statusBar()->addPermanentWidget(statusLabel_);

    updateActions();

    // Restore client root
    QSettings settings;
    QString savedRoot = settings.value("psb_client_root").toString();
    if (!savedRoot.isEmpty()) {
        glWidget_->setClientRoot(savedRoot);
    }
}

bool MainWindow::openFile(const QString& path) {
    // Auto-detect client root from file path
    QSettings settings;
    if (settings.value("psb_client_root").toString().isEmpty()) {
        QDir dir = QFileInfo(path).absoluteDir();
        for (int i = 0; i < 8; ++i) {
            if (QDir(dir.absoluteFilePath("forkp")).exists()) {
                glWidget_->setClientRoot(dir.absolutePath());
                settings.setValue("psb_client_root", dir.absolutePath());
                break;
            }
            if (dir.dirName() == "res") {
                glWidget_->setClientRoot(dir.absoluteFilePath(".."));
                settings.setValue("psb_client_root", dir.absoluteFilePath(".."));
                break;
            }
            if (!dir.cdUp()) break;
        }
    }

    try {
        doc_ = Document::open(path);
    } catch (const std::exception& e) {
        QMessageBox::warning(this, "Error", QString("Could not open %1:\n%2").arg(QFileInfo(path).fileName(), e.what()));
        return false;
    }
    undoStack_->clear();
    loaded_ = true;
    glWidget_->setEmbeddedTextures(doc_.textures);
    setTitle();
    updateActions();
    preview(true);
    buildTree();

    if (doc_.isEffect()) {
        int missing = 0, hidden = 0;
        for (const auto& e : doc_.emitters) {
            missing += e->missing;
            hidden += e->hidden;
        }
        QString text = QString("Emitters: %1").arg(doc_.emitters.size());
        if (missing) text += QString(" | %1 without a .psb").arg(missing);
        if (hidden) text += QString(" | %1 hidden in the project").arg(hidden);
        if (doc_.kind == Document::Kind::Package) text += QString(" | textures in the package: %1").arg(doc_.textures.size());
        statusLabel_->setText(text);
    } else {
        const auto& psb = doc_.emitters[0]->psb;
        statusLabel_->setText(
            QString("%1 tex | %2 keys | %3 bytes | %4")
                .arg(psb.num_assets)
                .arg(psb.anim_track.empty() ? 0 : psb.anim_track[0].keys.size())
                .arg(doc_.emitters[0]->original.size())
                .arg(psb.textures.empty() ? "no textures" : QString::fromStdString(psb.textures[0])));
    }
    return true;
}

void MainWindow::setTitle() {
    QString title = "PSB Editor - " + QFileInfo(doc_.path).fileName().replace("[*]", "[*][*]") + "[*]";
    if (doc_.isEffect()) title += QString(" (emitters: %1)").arg(doc_.emitters.size());
    setWindowTitle(title);
}

void MainWindow::updateActions() {
    exportAction_->setEnabled(loaded_ && doc_.isProject());
    extractAction_->setEnabled(loaded_ && doc_.kind == Document::Kind::Package);
    showHiddenAction_->setEnabled(loaded_ && doc_.isProject());
}

void MainWindow::preview(bool resetCamera) {
    if (!loaded_) return;
    if (!doc_.isEffect()) {
        glWidget_->loadEmitter(doc_.emitters[0]->psb);
        if (resetCamera) glWidget_->frameAllEmitters();
        return;
    }
    std::vector<const lu::assets::PsbFile*> psbs;
    for (const auto& e : doc_.emitters) psbs.push_back(e->missing || (e->hidden && !showHiddenAction_->isChecked()) ? nullptr : &e->psb);
    glWidget_->loadEffect(doc_.effect, psbs, resetCamera);
}

int MainWindow::selectedEmitter() const {
    if (!doc_.isEffect()) return 0;
    QTreeWidgetItem* item = tree_->currentItem();
    while (item && item->parent()) item = item->parent();
    const int i = item ? tree_->indexOfTopLevelItem(item) : 0;
    return i >= 0 && i < static_cast<int>(doc_.emitters.size()) ? i : 0;
}

void MainWindow::onFileOpen() {
    QSettings settings;
    QString lastDir = settings.value("psb_last_open_dir").toString();
    QString path = qt_common::FileBrowserDialog::getOpenFileName(this,
        "Open Particle File", lastDir,
        "Particle Files (*.psb *.txt *.peb *.pkg);;PSB Files (*.psb);;Effect Files (*.txt);;"
        "Particle Studio Projects (*.peb);;Particle Studio Packages (*.pkg);;All Files (*)");
    if (!path.isEmpty() && confirmDiscard()) {
        settings.setValue("psb_last_open_dir", QFileInfo(path).absolutePath());
        openFile(path);
    }
}

// Asks about unsaved changes. False when the user wants to stay with the file.
bool MainWindow::confirmDiscard() {
    if (!loaded_ || undoStack_->isClean()) return true;
    switch (QMessageBox::question(this, "Unsaved Changes", QString("Save the changes to %1?").arg(QFileInfo(doc_.path).fileName()),
                                  QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save)) {
        case QMessageBox::Save: return saveToFile(doc_.path);
        case QMessageBox::Discard: return true;
        default: return false;
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (confirmDiscard()) event->accept();
    else event->ignore();
}

// Asks before replacing files that exist in the folder.
static bool confirmReplace(QWidget* parent, const QString& folder, const QStringList& files) {
    QStringList there;
    for (const auto& f : files)
        if (QFileInfo::exists(QDir(folder).filePath(f))) there << f;
    if (there.isEmpty()) return true;
    const QString list = there.mid(0, 10).join("\n") + (there.size() > 10 ? QString("\n... and %1 more").arg(there.size() - 10) : QString());
    return QMessageBox::question(parent, "Replace Files?", "These files are already there:\n\n" + list + "\n\nReplace them?") ==
           QMessageBox::Yes;
}

void MainWindow::onSave() {
    if (!loaded_) return;
    if (saveToFile(doc_.path)) statusBar()->showMessage(QString("Saved: %1").arg(doc_.path), 5000);
}

void MainWindow::onSaveAs() {
    if (!loaded_) return;
    QString filter, suffix;
    switch (doc_.kind) {
        case Document::Kind::Psb: filter = "PSB Files (*.psb)"; suffix = ".psb"; break;
        case Document::Kind::Effect: filter = "Effect Files (*.txt)"; suffix = ".txt"; break;
        case Document::Kind::Project: filter = "Particle Studio Projects (*.peb)"; suffix = ".peb"; break;
        case Document::Kind::Package: filter = "Particle Studio Packages (*.pkg)"; suffix = ".pkg"; break;
    }
    QString path = qt_common::FileBrowserDialog::getSaveFileName(this, "Save As", doc_.path, filter + ";;All Files (*)");
    if (path.isEmpty()) return;
    if (QFileInfo(path).suffix().isEmpty()) path += suffix;
    // The file dialog has asked about the effect itself only.
    if (!confirmReplace(this, QFileInfo(path).absolutePath(), doc_.emitterFilesFor(path))) return;
    if (saveToFile(path)) {
        setTitle();
        statusBar()->showMessage(QString("Saved: %1").arg(path), 5000);
    }
}

bool MainWindow::saveToFile(const QString& path) {
    try {
        doc_.save(path);
        undoStack_->setClean();
        return true;
    } catch (const std::exception& e) {
        QMessageBox::warning(this, "Not Saved", e.what());
        return false;
    }
}

// Pick a folder and ask before replacing files in it. Empty when cancelled.
static QString chooseFolder(QWidget* parent, const QString& title, const QString& start, const QStringList& files) {
    const QString folder = QFileDialog::getExistingDirectory(parent, title, start, QFileDialog::DontUseNativeDialog);
    return !folder.isEmpty() && confirmReplace(parent, folder, files) ? folder : QString();
}

void MainWindow::onExportGameFiles() {
    if (!loaded_ || !doc_.isProject()) return;
    try {
        const QString folder = chooseFolder(this, "Export Game Files", QFileInfo(doc_.path).absolutePath(), doc_.exportGameFiles({}, false));
        if (folder.isEmpty()) return;
        const auto files = doc_.exportGameFiles(folder);
        QMessageBox::information(this, "Export Game Files",
            QString("Wrote %1 files to:\n%2\n\nA project does not hold the effect settings FACING, LOOP, TRAIL, DIST and so on. "
                    "They are at the game's defaults; add them to the .txt where the effect needs them.").arg(files.size()).arg(folder));
    } catch (const std::exception& e) {
        QMessageBox::warning(this, "Not Exported", e.what());
    }
}

void MainWindow::onExtractPackage() {
    if (!loaded_ || doc_.kind != Document::Kind::Package) return;
    try {
        const QString folder = chooseFolder(this, "Extract Package", QFileInfo(doc_.path).absolutePath(), doc_.extractPackage({}, false));
        if (folder.isEmpty()) return;
        const auto files = doc_.extractPackage(folder);
        QMessageBox::information(this, "Extract Package", QString("Wrote %1 files to:\n%2").arg(files.size()).arg(folder));
    } catch (const std::exception& e) {
        QMessageBox::warning(this, "Not Extracted", e.what());
    }
}

void MainWindow::onSetClientRoot() {
    QSettings settings;
    QString current = settings.value("psb_client_root").toString();
    QString dir = QFileDialog::getExistingDirectory(
        this, "Select Client Root (containing res/)", current,
        QFileDialog::DontUseNativeDialog);
    if (!dir.isEmpty()) {
        settings.setValue("psb_client_root", dir);
        glWidget_->setClientRoot(dir);
        statusBar()->showMessage(QString("Client root: %1").arg(dir), 5000);
    }
}

void MainWindow::onEditTextures() {
    if (!loaded_) return;

    QSettings settings;
    QString root = settings.value("psb_client_root").toString();

    int index = 0;
    if (doc_.emitters.size() > 1) {
        // Let the user pick which emitter to edit
        QStringList items;
        for (size_t i = 0; i < doc_.emitters.size(); ++i)
            items << QString("Emitter %1 (%2) - %3 tex").arg(i)
                         .arg(QString::fromStdString(doc_.effect.emitters[i].name)).arg(doc_.emitters[i]->psb.textures.size());
        bool ok;
        const QString chosen = QInputDialog::getItem(this, "Edit Textures", "Select emitter:", items, selectedEmitter(), false, &ok);
        index = static_cast<int>(items.indexOf(chosen));
        if (!ok || index < 0) return;
    }
    if (doc_.emitters.empty() || doc_.emitters[index]->missing) return;

    auto emitter = doc_.emitters[index];
    const EmitterDoc before = *emitter;
    TextureEditorDialog dlg(emitter->psb, root, doc_.textures, this);
    dlg.exec();
    if (!dlg.wasModified()) return;
    emitter->psb.num_assets = static_cast<int32_t>(emitter->psb.texture_uv_rects.size());  // `assets` follows on saving
    emitter->texturesDirty = true;
    undoStack_->push(new EditEmitterCommand(this, "Edit Textures", emitter, before));
}

void MainWindow::onAddKeyframe() {
    if (!loaded_ || doc_.emitters.empty()) return;
    const auto emitter = doc_.emitters[selectedEmitter()];
    auto& doc = *emitter;
    if (doc.missing) return;
    auto& psb = doc.psb;
    const EmitterDoc before = doc;

    // A key is a frame number plus a whole emitter info: snapshot the current emitter.
    if (psb.anim_track.empty()) {
        lu::assets::PsbAnimTrack tr;
        tr.flags = 0;  // stepped; set bits under Animation Track to interpolate fields
        psb.anim_track.push_back(std::move(tr));
    }
    auto& tr = psb.anim_track[0];
    lu::assets::PsbAnimKey key;
    key.info = static_cast<const lu::assets::PsbEmitterInfo&>(psb);
    key.info.anim_track.clear();    // keys do not nest further
    key.info.custom_data.clear();   // LU's keys carry no custom data
    key.frame = tr.keys.empty() ? 0 : tr.keys.back().frame + static_cast<uint32_t>(tr.fps > 0 ? tr.fps : 60);
    tr.keys.push_back(std::move(key));
    doc.layoutDirty = true;

    const QString done = QString("Added key %1 at frame %2").arg(tr.keys.size() - 1).arg(tr.keys.back().frame);
    undoStack_->push(new EditEmitterCommand(this, "Add Keyframe", emitter, before));
    statusBar()->showMessage(done, 5000);
}

void MainWindow::onRemoveKeyframe() {
    if (!loaded_ || doc_.emitters.empty()) return;
    const auto emitter = doc_.emitters[selectedEmitter()];
    auto& doc = *emitter;
    if (doc.psb.anim_track.empty()) return;
    const EmitterDoc before = doc;

    auto& keys = doc.psb.anim_track[0].keys;
    if (!keys.empty()) keys.pop_back();
    const size_t left = keys.size();
    if (left == 0) doc.psb.anim_track.clear();
    doc.layoutDirty = true;

    undoStack_->push(new EditEmitterCommand(this, "Remove Keyframe", emitter, before));
    statusBar()->showMessage(QString("Removed key. %1 remaining").arg(left), 5000);
}

void MainWindow::onAddEmitter() {
    if (!loaded_ || doc_.kind != Document::Kind::Effect) {
        QMessageBox::information(this, "Not an Effect",
            "Emitters can only be added to an effect .txt file.");
        return;
    }

    bool ok;
    QString name = QInputDialog::getText(this, "Add Emitter", "Emitter name (PSB filename without .psb):",
                                          QLineEdit::Normal, "", &ok);
    if (!ok || name.isEmpty()) return;

    lu::assets::EffectEmitter ee;  // starts with an identity transform
    ee.name = name.toStdString();
    auto emitter = doc_.loadEffectEmitter(ee.name);
    undoStack_->push(new EmitterListCommand(this, true, std::move(ee), std::move(emitter)));
    statusBar()->showMessage(doc_.emitters.back()->missing
        ? QString("Added emitter %1, but there is no such .psb next to the effect").arg(name)
        : QString("Added emitter: %1").arg(name), 5000);
}

void MainWindow::onRemoveEmitter() {
    if (!loaded_ || doc_.kind != Document::Kind::Effect || doc_.effect.emitters.empty()) return;

    undoStack_->push(new EmitterListCommand(this, false, doc_.effect.emitters.back(), doc_.emitters.back()));
    statusBar()->showMessage(
        QString("Removed emitter. %1 remaining").arg(doc_.effect.emitters.size()), 5000);
}

void MainWindow::onTogglePlay() {
    if (!loaded_) return;
    glWidget_->setPlaying(!glWidget_->isPlaying());
    statusBar()->showMessage(glWidget_->isPlaying() ? "Playing" : "Paused", 2000);
}

void MainWindow::onRestart() {
    if (!loaded_) return;
    preview(false);
    statusBar()->showMessage("Restarted", 2000);
}

void MainWindow::applyChanges() {
    preview(false);
}

static void updateColorSwatch(QTreeWidgetItem* item, const lu::assets::PsbColor& c) {
    item->setText(1, QString("(%1, %2, %3, %4)")
        .arg(static_cast<double>(c.r), 0, 'f', 3)
        .arg(static_cast<double>(c.g), 0, 'f', 3)
        .arg(static_cast<double>(c.b), 0, 'f', 3)
        .arg(static_cast<double>(c.a), 0, 'f', 3));

    int r = std::clamp(static_cast<int>(c.r * 255), 0, 255);
    int g = std::clamp(static_cast<int>(c.g * 255), 0, 255);
    int b = std::clamp(static_cast<int>(c.b * 255), 0, 255);
    item->setBackground(1, QBrush(QColor(r, g, b)));
    int lum = (r * 299 + g * 587 + b * 114) / 1000;
    item->setForeground(1, QBrush(lum < 128 ? Qt::white : Qt::black));
}

// ── Tree item editing ────────────────────────────────────────────────────────

void MainWindow::onTreeItemChanged(QTreeWidgetItem* item, int column) {
    if (buildingTree_ || column != 1) return;

    auto it = bindings_.find(item);
    if (it == bindings_.end()) return;

    const auto& binding = it->second;
    QString text = item->text(1).trimmed();
    if (!binding.unit.isEmpty() && text.endsWith(binding.unit))
        text = text.left(text.size() - binding.unit.size()).trimmed();

    bool ok = false;
    double newVal = 0;

    switch (binding.type) {
        case FieldBinding::Float:
            newVal = text.toFloat(&ok);
            break;
        case FieldBinding::Uint:
            newVal = static_cast<double>(text.toUInt(&ok));
            break;
        case FieldBinding::Int:
            newVal = static_cast<double>(text.toInt(&ok));
            break;
        case FieldBinding::Hex:
            if (text.startsWith("0x", Qt::CaseInsensitive)) text = text.mid(2);
            newVal = static_cast<double>(text.toUInt(&ok, 16));
            if (!ok) newVal = static_cast<double>(text.toUInt(&ok));
            break;
    }
    if (!ok) return;

    double oldVal;
    if (binding.type == FieldBinding::Uint || binding.type == FieldBinding::Hex)
        oldVal = *static_cast<uint32_t*>(binding.ptr());
    else if (binding.type == FieldBinding::Int)
        oldVal = *static_cast<int32_t*>(binding.ptr());
    else
        oldVal = *static_cast<float*>(binding.ptr());

    if (oldVal == newVal) return;

    undoStack_->push(new EditFieldCommand(this, item->text(0), binding, oldVal, newVal));
}

// An effect can name an emitter twice: its fields are in the tree twice, too.
void MainWindow::refreshField(void* field) {
    buildingTree_ = true;  // suppress itemChanged signal
    for (const auto& [item, binding] : bindings_) {
        if (binding.ptr() != field) continue;
        showValue(item, binding);
        if (auto it = colorItems_.find(item->parent()); it != colorItems_.end()) updateColorSwatch(it->first, *it->second);
    }
    buildingTree_ = false;
}

void MainWindow::showValue(QTreeWidgetItem* item, const FieldBinding& binding) {
    void* ptr = binding.ptr();
    switch (binding.type) {
        case FieldBinding::Float: {
            QString text = QString::number(static_cast<double>(*static_cast<float*>(ptr)), 'f', 4);
            if (!binding.unit.isEmpty()) text += " " + binding.unit;
            item->setText(1, text);
            break;
        }
        case FieldBinding::Uint:
            item->setText(1, QString::number(*static_cast<uint32_t*>(ptr)));
            break;
        case FieldBinding::Int:
            item->setText(1, QString::number(*static_cast<int32_t*>(ptr)));
            break;
        case FieldBinding::Hex:
            item->setText(1, QString("0x%1").arg(*static_cast<uint32_t*>(ptr), 8, 16, QChar('0')));
            break;
    }
}

// ── Undo command ─────────────────────────────────────────────────────────────

EditFieldCommand::EditFieldCommand(MainWindow* window, const QString& name, MainWindow::FieldBinding binding,
                                   double oldVal, double newVal)
    : QUndoCommand(QString("Edit %1").arg(name))
    , window_(window), binding_(std::move(binding))
    , oldVal_(oldVal), newVal_(newVal)
{}

void EditFieldCommand::undo() { set(oldVal_); }
void EditFieldCommand::redo() { set(newVal_); }

void EditFieldCommand::set(double value) {
    void* ptr = binding_.ptr();
    if (binding_.type == MainWindow::FieldBinding::Uint ||
        binding_.type == MainWindow::FieldBinding::Hex)
        *static_cast<uint32_t*>(ptr) = static_cast<uint32_t>(value);
    else if (binding_.type == MainWindow::FieldBinding::Int)
        *static_cast<int32_t*>(ptr) = static_cast<int32_t>(value);
    else
        *static_cast<float*>(ptr) = static_cast<float>(value);
    window_->refreshField(ptr);
    window_->applyChanges();
}

bool EditFieldCommand::mergeWith(const QUndoCommand* other) {
    auto* cmd = static_cast<const EditFieldCommand*>(other);
    if (cmd->binding_.ptr() != binding_.ptr()) return false;
    newVal_ = cmd->newVal_;
    return true;
}

// ── Tree building ────────────────────────────────────────────────────────────

QTreeWidgetItem* MainWindow::addField(QTreeWidgetItem* parent, const QString& name, FieldBinding::Type type, void* field,
                                      const QString& unit) {
    auto* item = new QTreeWidgetItem(parent);
    item->setFlags(item->flags() | Qt::ItemIsEditable);
    item->setText(0, name);
    const FieldBinding binding{type, fieldBase_, static_cast<char*>(field) - fieldBase_(), unit};
    showValue(item, binding);
    bindings_[item] = binding;
    return item;
}

QTreeWidgetItem* MainWindow::addFloat(QTreeWidgetItem* parent, const QString& name, float& ref, const QString& unit) {
    return addField(parent, name, FieldBinding::Float, &ref, unit);
}
QTreeWidgetItem* MainWindow::addUint(QTreeWidgetItem* parent, const QString& name, uint32_t& ref) {
    return addField(parent, name, FieldBinding::Uint, &ref);
}
QTreeWidgetItem* MainWindow::addInt(QTreeWidgetItem* parent, const QString& name, int32_t& ref) {
    return addField(parent, name, FieldBinding::Int, &ref);
}
QTreeWidgetItem* MainWindow::addHex(QTreeWidgetItem* parent, const QString& name, uint32_t& ref) {
    return addField(parent, name, FieldBinding::Hex, &ref);
}

void MainWindow::addReadonly(QTreeWidgetItem* parent, const QString& name, const QString& v) {
    auto* item = new QTreeWidgetItem(parent);
    item->setText(0, name);
    item->setText(1, v);
}

void MainWindow::addColor(QTreeWidgetItem* parent, const QString& name,
                           lu::assets::PsbColor& c) {
    auto* item = new QTreeWidgetItem(parent);
    item->setText(0, name);
    updateColorSwatch(item, c);
    colorItems_[item] = &c;

    // Add editable sub-items for each component
    addFloat(item, "R", c.r);
    addFloat(item, "G", c.g);
    addFloat(item, "B", c.b);
    addFloat(item, "A", c.a);
}

void MainWindow::onTreeItemDoubleClicked(QTreeWidgetItem* item, int column) {
    if (!item || !loaded_) return;

    // Color swatch — open color picker
    auto it = colorItems_.find(item);
    if (it == colorItems_.end()) return;

    lu::assets::PsbColor* c = it->second;
    QColor initial(
        std::clamp(static_cast<int>(c->r * 255), 0, 255),
        std::clamp(static_cast<int>(c->g * 255), 0, 255),
        std::clamp(static_cast<int>(c->b * 255), 0, 255),
        std::clamp(static_cast<int>(c->a * 255), 0, 255));

    QColorDialog dlg(initial, this);
    dlg.setOption(QColorDialog::ShowAlphaChannel, true);
    if (dlg.exec() != QDialog::Accepted) return;

    // The picker knows 256 steps up to 1: only the parts changed in it are written.
    const QColor chosen = dlg.currentColor();
    const std::pair<int, int> parts[] = {{initial.red(), chosen.red()}, {initial.green(), chosen.green()},
                                         {initial.blue(), chosen.blue()}, {initial.alpha(), chosen.alpha()}};
    if (std::all_of(std::begin(parts), std::end(parts), [](const auto& p) { return p.first == p.second; })) return;
    undoStack_->beginMacro(QString("Edit %1").arg(item->text(0)));
    for (int i = 0; i < 4; ++i) {  // the child items R, G, B, A
        auto* child = item->child(i);
        const auto& binding = bindings_.at(child);
        if (parts[i].first != parts[i].second)
            undoStack_->push(new EditFieldCommand(this, child->text(0), binding, *static_cast<float*>(binding.ptr()),
                                                  static_cast<float>(parts[i].second / 255.0)));
    }
    undoStack_->endMacro();
}

void MainWindow::buildTree() {
    buildingTree_ = true;
    tree_->clear();
    bindings_.clear();
    colorItems_.clear();
    if (!loaded_) { buildingTree_ = false; return; }

    if (doc_.isEffect()) {
        // Effect mode: each emitter gets its own subtree

        for (size_t i = 0; i < doc_.effect.emitters.size(); ++i) {
            auto& ee = doc_.effect.emitters[i];
            auto& emitter = *doc_.emitters[i];
            auto* emRoot = new QTreeWidgetItem(tree_);
            emRoot->setText(0, QString("Emitter %1: %2").arg(i).arg(QString::fromStdString(ee.name)));
            if (emitter.missing) emRoot->setText(1, "no .psb with this name");
            else if (emitter.hidden) emRoot->setText(1, "hidden in the project");
            emRoot->setExpanded(true);

            // Effect properties for this emitter
            auto* props = new QTreeWidgetItem(emRoot);
            props->setText(0, "Effect Properties");
            props->setExpanded(true);
            fieldBase_ = [this, i] { return reinterpret_cast<char*>(&doc_.effect.emitters[i]); };
            addFloat(props, "Position X", ee.transform[12]);
            addFloat(props, "Position Y", ee.transform[13]);
            addFloat(props, "Position Z", ee.transform[14]);
            if (!doc_.isProject()) {
            addFloat(props, "Max Distance (DIST)", ee.dist);
            addFloat(props, "Min Distance (DMIN)", ee.dmin);
            auto flag = [&](const QString& name, int32_t& value, const QString& tip) {
                auto* item = addInt(props, name, value);
                item->setToolTip(0, tip);
                item->setToolTip(1, tip);
            };
            flag("Facing (FACING)", ee.facing, "0 or more: the PSB's facing flags. Below 0: keep the instance's facing");
            flag("Rotate (ROT)", ee.rot, "1: turns with the object it is attached to. 0: follows its position only");
            flag("Trail (TRAIL)", ee.trail, "1: particles that live at least TIME stay behind");
            addFloat(props, "Trail Detach Age (TIME)", ee.time, "s");
            flag("DS", ee.ds, "The client stores it and never reads it");
            flag("Sub-Emitter (SE)", ee.se, "1: only started by another emitter's particles");
            flag("Terrain Snap (MT)", ee.mt, "1: snapped to terrain, rotation flattened");
            flag("Loop (LOOP)", ee.loop, "1: restarts when its timeline ends");
            flag("Mirror (RSX)", ee.rsx, "1: half the particles mirrored in X");
            {
                QString prio = QString::number(ee.prio);
                for (const auto& e : ee.prio_list)
                    if (e.has_zone) prio += QString(", zone %1: %2").arg(e.zone).arg(e.value);
                addReadonly(props, "Priority (PRIO)", prio);
            }
            if (!ee.loaded)
                addReadonly(props, "Loaded", "No — the line does not start with \"EMITTERNAME: \"");
            }  // a project has none of these settings

            // PSB particle data for this emitter
            if (!emitter.missing) buildPsbTree(emRoot, doc_.emitters[i]);
        }
    } else {
        // Single PSB mode
        buildPsbTree(nullptr, doc_.emitters[0]);
    }

    tree_->expandToDepth(1);
    buildingTree_ = false;
}

// What an emitter and each key of its animation have alike.
void MainWindow::buildInfoTree(QTreeWidgetItem* parent, lu::assets::PsbEmitterInfo& p, bool key) {
    auto makeSection = [&](const QString& label) -> QTreeWidgetItem* {
        auto* item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
        item->setText(0, label);
        return item;
    };

    // Colors — official ForkParticle names from MediaFX
    auto* colors = makeSection("Colors");
    colors->setExpanded(!key);
    addColor(colors, "Initial Color (*PICOLOR)", p.initial_color);
    addColor(colors, "Transitional Color 1 (*PTCOLOR1)", p.trans_color_1);
    addColor(colors, "Transitional Color 2 (*PTCOLOR2)", p.trans_color_2);
    addColor(colors, "Final Color (*PFCOLOR)", p.final_color);
    addColor(colors, "Tint (*TINT)", p.tint);
    addFloat(colors, "Color Ratio 1 (*PCOLORRATIO)", p.color_ratio_1);
    addFloat(colors, "Color Ratio 2 (*PCOLORRATIO2)", p.color_ratio_2);

    // Particle Properties
    auto* particle = makeSection("Particle Properties");
    particle->setExpanded(!key);
    addFloat(particle, "Life Min (*PLIFEMIN)", p.life_min, "s");
    addFloat(particle, "Life Max (*PLIFEVAR)", p.life_var, "s");
    addFloat(particle, "Velocity Min (*PVELMIN)", p.vel_min, "u/s");
    addFloat(particle, "Velocity Max (*PVELVAR)", p.vel_var, "u/s");

    // Scale
    auto* size = makeSection("Scale");
    size->setExpanded(!key);
    addFloat(size, "Initial Scale Max (*PISCALE)", p.initial_scale);
    addFloat(size, "Transitional Scale Max (*PTSCALE)", p.trans_scale);
    addFloat(size, "Final Scale Max (*PFSCALE)", p.final_scale);
    addFloat(size, "Scale Ratio (*PSCALERATIO)", p.scale_ratio);
    addFloat(size, "Scale X (*SCALE[0])", p.scale[0]);
    addFloat(size, "Scale Y (*SCALE[1])", p.scale[1]);
    addFloat(size, "Scale Z (*SCALE[2])", p.scale[2]);
    addFloat(size, "Scale W (*SCALE[3])", p.scale[3]);
    addFloat(size, "Initial Scale Min (*ISCALEMIN)", p.iscale_var);
    addFloat(size, "Transitional Scale Min (*TSCALEMIN)", p.tscale_var);
    addFloat(size, "Final Scale Min (*FSCALEMIN)", p.fscale_var);

    // Rotation & Drag
    auto* rot = makeSection("Rotation / Drag");
    addFloat(rot, "Rotation Min (*PROTMIN)", p.rot_min, "rad/s");
    addFloat(rot, "Rotation Max (*PROTVAR)", p.rot_var, "rad/s");
    addFloat(rot, "Drag (*PDRAG)", p.drag);
    addFloat(rot, "Rotation X (*ROTATION[0])", p.rotation[0], "deg");
    addFloat(rot, "Rotation Y (*ROTATION[1])", p.rotation[1], "deg");
    addFloat(rot, "Rotation Z (*ROTATION[2])", p.rotation[2], "deg");
    addFloat(rot, "Rotation W (*ROTATION[3])", p.rotation[3], "deg");

    // Emitter Properties
    auto* emitter = makeSection("Emitter Properties");
    emitter->setExpanded(!key);
    addFloat(emitter, "Emit Rate (*ERATE)", p.emit_rate, "/s");
    addFloat(emitter, "Gravity (*EGRAVITY)", p.gravity, "u/s2");
    addFloat(emitter, "Cone Radius (*ECONERAD)", p.cone_radius, "spread at 10 units");
    addFloat(emitter, "Max Particles (*EMAXPARTICLE)", p.max_particles);
    addFloat(emitter, "Plane W (*EPLANEW)", p.plane_w);
    addFloat(emitter, "Plane H (*EPLANEH)", p.plane_h);
    addFloat(emitter, "Plane D (*EPLANED)", p.plane_d);
    addUint(emitter, "Volume Type (*EVOLUME)", p.volume_type);
    addFloat(emitter, "Sim Life (*ESIMLIFE)", p.sim_life, "s");
    addFloat(emitter, "Emitter Life (*ELIFE)", p.emitter_life, "s");
    addInt(emitter, "Burst Count (*NBURST)", p.num_burst);

    // Rendering
    auto* render = makeSection("Rendering");
    addReadonly(render, "Blend Mode",
        QString("%1 (%2)").arg(blendModeName(p.blend_mode)).arg(p.blend_mode));
    addInt(render, "Blend Mode ID (*EBLENDMODE)", p.blend_mode);
    addFloat(render, "Time Delta Mult (*TDELTAMULT)", p.time_delta_mult, "x");
    addFloat(render, "Anim Speed (*ANMSPEED)", p.anim_speed);
    addReadonly(render, "Emission Assets (*NUMEMISSIONASSETS)", QString::number(p.num_emission_assets));

    // Bounds
    auto* bounds = makeSection("Bounds (AABB)");
    addFloat(bounds, "Min X", p.bounds_min[0]);
    addFloat(bounds, "Min Y", p.bounds_min[1]);
    addFloat(bounds, "Min Z", p.bounds_min[2]);
    addFloat(bounds, "Max X", p.bounds_max[0]);
    addFloat(bounds, "Max Y", p.bounds_max[1]);
    addFloat(bounds, "Max Z", p.bounds_max[2]);

    // Emitter Offset
    auto* offset = makeSection("Emitter Offset (*OFFSET)");
    addFloat(offset, "Offset X", p.emitter_offset_x);
    addFloat(offset, "Offset Y", p.emitter_offset_y);
    addFloat(offset, "Offset Z", p.emitter_offset_z);
}

void MainWindow::buildPsbTree(QTreeWidgetItem* parent, const std::shared_ptr<EmitterDoc>& doc) {
    auto& p = doc->psb;
    fieldBase_ = [doc] { return reinterpret_cast<char*>(&doc->psb); };

    // Sections go to the tree's root without a parent
    auto makeSection = [&](const QString& label) -> QTreeWidgetItem* {
        auto* item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
        item->setText(0, label);
        return item;
    };

    // Header (read-only)
    auto* hdr = makeSection("Header");
    hdr->setText(0, "Header");
    hdr->setExpanded(true);
    addReadonly(hdr, "Format Version", QString::number(p.section_offset));
    addReadonly(hdr, "Info Size", QString::number(p.data_size));
    addReadonly(hdr, "MediaFX Emitter Serial", QString::number(p.particle_id));
    if (!p.group_name_string().empty())
        addReadonly(hdr, "Group Name", QString::fromStdString(p.group_name_string()));
    addHex(hdr, "Flags (*PFLAGS)", p.flags);
    // Decode and show particle rendering mode from flags
    {
        auto mode = lu::assets::decode_particle_mode(p.flags);
        static const char* modeNames[] = {
            "Faces the camera", "Faces +X", "Flat, faces -Y",
            "Faces the attached object's X", "Flat on the emitter", "Faces away from the emitter",
            "Along its velocity", "Upright, faces the camera", "Always upright, faces the camera",
            "Upright, faces the camera (2)"
        };
        int mi = static_cast<int>(mode);
        QString modeStr = (mi >= 0 && mi <= 9) ? modeNames[mi] : "Unknown";
        addReadonly(hdr, "Particle Mode", QString("%1 (%2)").arg(modeStr).arg(mi));
        if (p.flags & 0x100) addReadonly(hdr, "Follows Path", "Yes, no drag or forces (flags & 0x100)");
        if (p.flags & 0x200000) addReadonly(hdr, "Spin Direction", "Always positive (flags & 0x200000)");
        if (p.flags & 0x400000) addReadonly(hdr, "Spin Direction", "Always negative (flags & 0x400000)");
    }

    buildInfoTree(parent, p);

    // Path Properties
    auto* path = makeSection("Path Properties");
    addFloat(path, "Path Distance Min", p.path_dist_min);
    addFloat(path, "Path Distance Var", p.path_dist_var);
    addFloat(path, "Path Speed", p.path_speed);
    if (p.path_curve) {
        addReadonly(path, "Path Curve", QString("%1 points, length %2 (flags %3)")
            .arg(p.path_curve->points.size())
            .arg(static_cast<double>(p.path_curve->length), 0, 'f', 3)
            .arg(p.path_flags));
    }

    // Point forces (sub_01093fc0): strength 0 disables a force
    auto* forces = makeSection(QString("Point Forces (%1)").arg(p.forces.size()));
    for (size_t i = 0; i < p.forces.size(); ++i) {
        auto& f = p.forces[i];
        fieldBase_ = [doc, i] { return reinterpret_cast<char*>(&doc->psb.forces[i]); };
        auto* fi = new QTreeWidgetItem(forces);
        fi->setText(0, QString("Force %1").arg(i));
        int t = static_cast<int>(f.type);
        fi->setText(1, t == 0 ? "repel" : t == 1 ? "attract" : t == 2 ? "turbulence" : "unknown");
        addFloat(fi, "Position X", f.position[0]);
        addFloat(fi, "Position Y", f.position[1]);
        addFloat(fi, "Position Z", f.position[2]);
        addFloat(fi, "Strength", f.strength);
        addFloat(fi, "Radius", f.radius);
        addFloat(fi, "Type (0 repel, 1 attract, 2 turbulence)", f.type);
    }

    // Child emitters (reference assets), spawned from particles by name
    if (!p.ref_assets.empty()) {
        auto* refs = makeSection(QString("Child Emitters (%1)").arg(p.ref_assets.size()));
        for (size_t i = 0; i < p.ref_assets.size(); ++i)
            addReadonly(refs, QString("Ref %1").arg(i), QString::fromStdString(p.ref_assets[i].key_string()));
    }

    // Custom data chunks (Particle Studio plugins; LU does not read them)
    if (!p.custom_data.empty()) {
        auto* cd = makeSection(QString("Custom Data (%1 chunks)").arg(p.custom_data.size()));
        for (size_t i = 0; i < p.custom_data.size(); ++i) {
            const auto& c = p.custom_data[i];
            QString v = QString("type %1, version %2, %3 bytes").arg(c.type).arg(c.version).arg(c.data.size());
            if (auto d = c.as_custom_data())
                v += QString(", plugin instance %1").arg(d->instance_id);
            addReadonly(cd, QString("Chunk %1").arg(i), v);
        }
    }

    // Textures — each entry is a sprite variant randomly assigned to particles
    auto* tex = makeSection(QString("Sprite Textures (%1)").arg(p.textures.size()));
    tex->setExpanded(true);
    addReadonly(tex, "Edit textures with Edit > Edit Textures (Ctrl+T)", "");
    for (size_t i = 0; i < p.textures.size(); ++i) {
        auto* texItem = new QTreeWidgetItem(tex);
        texItem->setText(0, QString("Sprite %1").arg(i));
        texItem->setText(1, QString::fromStdString(p.textures[i]));
        if (i < p.texture_uv_rects.size()) {
            const auto& uv = p.texture_uv_rects[i];
            addReadonly(texItem, "UV Rect",
                QString("(%1, %2) - (%3, %4)")
                    .arg(static_cast<double>(uv.u_min), 0, 'f', 3)
                    .arg(static_cast<double>(uv.v_min), 0, 'f', 3)
                    .arg(static_cast<double>(uv.u_max), 0, 'f', 3)
                    .arg(static_cast<double>(uv.v_max), 0, 'f', 3));
        }
    }

    // Animation track (if present): each key is a frame number plus a whole emitter info
    if (!p.anim_track.empty()) {
        auto& tr = p.anim_track[0];
        fieldBase_ = [doc] { return reinterpret_cast<char*>(&doc->psb.anim_track[0]); };
        auto* anim = makeSection(QString("Animation Track (%1 keys)").arg(tr.keys.size()));
        if (!tr.name_string().empty())
            addReadonly(anim, "Name", QString::fromStdString(tr.name_string()));
        addFloat(anim, "Frames per Second", tr.fps);
        addHex(anim, "Track Flags", tr.flags);
        addReadonly(anim, "Interpolates", trackFlagNames(tr.flags));

        for (size_t i = 0; i < tr.keys.size(); ++i) {
            auto& key = tr.keys[i];
            auto& kf = key.info;
            fieldBase_ = [doc, i] { return reinterpret_cast<char*>(&doc->psb.anim_track[0].keys[i]); };
            auto* kfItem = new QTreeWidgetItem(anim);
            kfItem->setText(0, QString("Key %1").arg(i));
            kfItem->setText(1, QString("frame %1").arg(key.frame));
            addUint(kfItem, "Frame", key.frame);
            addHex(kfItem, "Flags (*PFLAGS)", kf.flags);
            buildInfoTree(kfItem, kf, true);
            if (!kf.assets.empty())
                addReadonly(kfItem, "Textures", QString::number(kf.assets.size()));
            if (!kf.forces.empty())
                addReadonly(kfItem, "Point Forces", QString::number(kf.forces.size()));
        }
    }
}

// ── Whole emitters ───────────────────────────────────────────────────────────

EditEmitterCommand::EditEmitterCommand(MainWindow* window, const QString& text, std::shared_ptr<EmitterDoc> emitter, const EmitterDoc& before)
    : QUndoCommand(text), window_(window), emitter_(std::move(emitter)), before_(state(before)), after_(state(*emitter_))
{}

EditEmitterCommand::State EditEmitterCommand::state(const EmitterDoc& e) { return {e.psb, e.layoutDirty, e.texturesDirty}; }

void EditEmitterCommand::undo() { apply(before_); }
void EditEmitterCommand::redo() { apply(after_); }

// With the flags of that moment: a save in between has laid the file out for the other state.
void EditEmitterCommand::apply(const State& s) {
    emitter_->psb = s.psb;
    emitter_->layoutDirty = s.layoutDirty;
    emitter_->texturesDirty = s.texturesDirty;
    window_->preview(false);
    window_->buildTree();
}

EmitterListCommand::EmitterListCommand(MainWindow* window, bool add, lu::assets::EffectEmitter line, std::shared_ptr<EmitterDoc> emitter)
    : QUndoCommand(add ? "Add Emitter" : "Remove Emitter"), window_(window), add_(add), line_(std::move(line)), emitter_(std::move(emitter))
{}

void EmitterListCommand::undo() { apply(!add_); }
void EmitterListCommand::redo() { apply(add_); }

void EmitterListCommand::apply(bool add) {
    auto& doc = window_->doc_;
    if (add) {
        doc.effect.emitters.push_back(line_);
        doc.emitters.push_back(emitter_);
    } else {
        doc.effect.emitters.pop_back();
        doc.emitters.pop_back();
    }
    window_->preview(false);
    window_->setTitle();
    window_->buildTree();
}

} // namespace psb_editor
