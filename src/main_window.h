#pragma once

#include "document.h"

#include "forkparticle/psb/psb_reader.h"
#include "particle_gl_widget.h"

#include <QAction>
#include <QMainWindow>
#include <QLabel>
#include <QTreeWidget>
#include <QSlider>
#include <QUndoStack>

#include <functional>

namespace psb_editor {

class EditFieldCommand;
class EditTexturesCommand;

class MainWindow : public QMainWindow {
    Q_OBJECT
    friend class EditFieldCommand;
    friend class EditTexturesCommand;
public:
    explicit MainWindow(QWidget* parent = nullptr);

    bool openFile(const QString& path);

private slots:
    void onFileOpen();
    void onSave();
    void onSaveAs();
    void onSetClientRoot();
    void onTogglePlay();
    void onRestart();
    void onTreeItemChanged(QTreeWidgetItem* item, int column);
    void onTreeItemDoubleClicked(QTreeWidgetItem* item, int column);
    void onEditTextures();
    void onAddKeyframe();
    void onRemoveKeyframe();
    void onAddEmitter();
    void onRemoveEmitter();
    void onExportGameFiles();
    void onExtractPackage();

private:
    void buildTree();
    void buildPsbTree(QTreeWidgetItem* parent, lu::assets::PsbFile& p);
    void addColor(QTreeWidgetItem* parent, const QString& name, lu::assets::PsbColor& c);
    void addFloat(QTreeWidgetItem* parent, const QString& name, float& ref, const QString& unit = {});
    void addUint(QTreeWidgetItem* parent, const QString& name, uint32_t& ref);
    void addInt(QTreeWidgetItem* parent, const QString& name, int32_t& ref);
    void addHex(QTreeWidgetItem* parent, const QString& name, uint32_t& ref);
    void addReadonly(QTreeWidgetItem* parent, const QString& name, const QString& v);
    bool saveToFile(const QString& path);
    void applyChanges();
    void refreshTreeItem(QTreeWidgetItem* item);
    void preview(bool resetCamera);      // play the document as it is now
    void setTitle();
    void updateActions();
    int selectedEmitter() const;         // the one the tree's selection belongs to

    ParticleGLWidget* glWidget_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QLabel* speedLabel_ = nullptr;
    QLabel* emitLabel_ = nullptr;
    QUndoStack* undoStack_ = nullptr;

    Document doc_;
    QAction* exportAction_ = nullptr;
    QAction* extractAction_ = nullptr;
    QAction* showHiddenAction_ = nullptr;
    bool loaded_ = false;
    bool buildingTree_ = false;

public:
    struct FieldBinding {
        enum Type { Float, Uint, Int, Hex, ColorR, ColorG, ColorB, ColorA };
        Type type;
        void* ptr;
        QString unit;
    };

private:
    std::unordered_map<QTreeWidgetItem*, FieldBinding> bindings_;
    // Color swatch items → PsbColor* for color picker
    std::unordered_map<QTreeWidgetItem*, lu::assets::PsbColor*> colorItems_;
};

// Undo command for field edits
class EditFieldCommand : public QUndoCommand {
public:
    EditFieldCommand(MainWindow* window, QTreeWidgetItem* item,
                     MainWindow::FieldBinding binding,
                     double oldVal, double newVal);

    void undo() override;
    void redo() override;
    int id() const override { return 1; }
    bool mergeWith(const QUndoCommand* other) override;

private:
    MainWindow* window_;
    QTreeWidgetItem* item_;
    MainWindow::FieldBinding binding_;
    void set(double value);
    double oldVal_;  // double: a float cannot hold every 32-bit flag value
    double newVal_;
};

// Undo command for texture editor changes (add/remove/UV/path changes)
class EditTexturesCommand : public QUndoCommand {
public:
    struct State {
        std::vector<std::string> textures;
        std::vector<lu::assets::PsbFile::UVRect> uvs;
        std::vector<lu::assets::PsbAsset> assets;
    };
    static State state(const lu::assets::PsbFile& psb);

    EditTexturesCommand(MainWindow* window, std::shared_ptr<EmitterDoc> emitter, State before, State after);
    void undo() override;
    void redo() override;

private:
    void apply(const State& s);
    MainWindow* window_;
    std::shared_ptr<EmitterDoc> emitter_;
    State before_, after_;
};

} // namespace psb_editor
