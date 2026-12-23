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
class EditEmitterCommand;
class EmitterListCommand;

class MainWindow : public QMainWindow {
    Q_OBJECT
    friend class EditFieldCommand;
    friend class EditEmitterCommand;
    friend class EmitterListCommand;
public:
    explicit MainWindow(QWidget* parent = nullptr);

    bool openFile(const QString& path);  // does not ask about unsaved changes

    // A value of the open file. Found through its owner each time: adding a key or
    // undoing one moves the keys in memory.
    struct FieldBinding {
        enum Type { Float, Uint, Int, Hex };
        Type type;
        std::function<char*()> base;
        ptrdiff_t offset;
        QString unit;
        void* ptr() const { return base() + offset; }
    };

protected:
    void closeEvent(QCloseEvent* event) override;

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
    void buildPsbTree(QTreeWidgetItem* parent, const std::shared_ptr<EmitterDoc>& doc);
    void buildInfoTree(QTreeWidgetItem* parent, lu::assets::PsbEmitterInfo& p, bool key = false);
    void addColor(QTreeWidgetItem* parent, const QString& name, lu::assets::PsbColor& c);
    QTreeWidgetItem* addFloat(QTreeWidgetItem* parent, const QString& name, float& ref, const QString& unit = {});
    QTreeWidgetItem* addUint(QTreeWidgetItem* parent, const QString& name, uint32_t& ref);
    QTreeWidgetItem* addInt(QTreeWidgetItem* parent, const QString& name, int32_t& ref);
    QTreeWidgetItem* addHex(QTreeWidgetItem* parent, const QString& name, uint32_t& ref);
    // The field must lie in the object that fieldBase_ finds.
    QTreeWidgetItem* addField(QTreeWidgetItem* parent, const QString& name, FieldBinding::Type type, void* field, const QString& unit = {});
    void addReadonly(QTreeWidgetItem* parent, const QString& name, const QString& v);
    bool saveToFile(const QString& path);
    bool confirmDiscard();
    void applyChanges();
    void refreshField(void* field);
    void showValue(QTreeWidgetItem* item, const FieldBinding& binding);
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

    std::function<char*()> fieldBase_;
    std::unordered_map<QTreeWidgetItem*, FieldBinding> bindings_;
    // Color swatch items → PsbColor* for color picker
    std::unordered_map<QTreeWidgetItem*, lu::assets::PsbColor*> colorItems_;
};

// Undo command for field edits
class EditFieldCommand : public QUndoCommand {
public:
    EditFieldCommand(MainWindow* window, const QString& name, MainWindow::FieldBinding binding, double oldVal, double newVal);

    void undo() override;
    void redo() override;
    int id() const override { return 1; }
    bool mergeWith(const QUndoCommand* other) override;

private:
    MainWindow* window_;
    MainWindow::FieldBinding binding_;
    void set(double value);
    double oldVal_;  // double: a float cannot hold every 32-bit flag value
    double newVal_;
};

// Undo command for changes to an emitter's lists: textures and keys. The change has been made.
class EditEmitterCommand : public QUndoCommand {
public:
    EditEmitterCommand(MainWindow* window, const QString& text, std::shared_ptr<EmitterDoc> emitter, const EmitterDoc& before);
    void undo() override;
    void redo() override;

private:
    struct State {
        lu::assets::PsbFile psb;
        bool layoutDirty, texturesDirty;
    };
    static State state(const EmitterDoc& e);
    void apply(const State& s);
    MainWindow* window_;
    std::shared_ptr<EmitterDoc> emitter_;
    State before_, after_;
};

// Undo command for adding an emitter at the end of an effect, or removing the last one
class EmitterListCommand : public QUndoCommand {
public:
    EmitterListCommand(MainWindow* window, bool add, lu::assets::EffectEmitter line, std::shared_ptr<EmitterDoc> emitter);
    void undo() override;
    void redo() override;

private:
    void apply(bool add);
    MainWindow* window_;
    bool add_;
    lu::assets::EffectEmitter line_;
    std::shared_ptr<EmitterDoc> emitter_;
};

} // namespace psb_editor
