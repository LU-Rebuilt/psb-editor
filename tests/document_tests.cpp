// Tests for opening, saving, exporting and undoing.
//
//   psb_editor_tests                      made-up files
//   psb_editor_tests <list of paths>      also opens and saves every listed file: an unedited
//                                         file must come out byte for byte

#include "document.h"
#include "main_window.h"
#include "texture_editor.h"

#include "forkparticle/peb/peb_reader.h"
#include "forkparticle/peb/peb_writer.h"
#include "forkparticle/pkg/frkpkg_writer.h"
#include "forkparticle/psb/psb_reader.h"
#include "forkparticle/psb/psb_writer.h"

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <cstring>

using namespace psb_editor;
using namespace lu::assets;

static int failures = 0;
#define CHECK(x) \
    do { if (!(x)) { ++failures; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

static std::vector<uint8_t> read(const QString& p) {
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const auto b = f.readAll();
    return {b.begin(), b.end()};
}
static void write(const QString& p, const std::vector<uint8_t>& d) {
    QFile f(p);
    CHECK(f.open(QIODevice::WriteOnly));
    f.write(reinterpret_cast<const char*>(d.data()), static_cast<qint64>(d.size()));
}
static void write(const QString& p, const std::string& s) { write(p, std::vector<uint8_t>(s.begin(), s.end())); }

static PsbFile emitter(float life) {
    PsbFile p;
    p.life_min = p.life_var = life;
    PsbAsset a;
    a.type = 1;
    a.set_key("glow.tga");
    a.uv = {0, 0, 1, 1};
    p.assets = {a};
    psb_relayout(p);
    return p;
}

static PebFile project() {
    PebFile f;
    std::memcpy(f.header.data(), "PEB", 4);
    const uint32_t v[] = {110, 112, 0};
    std::memcpy(f.header.data() + 4, v, 12);
    for (const char* name : {"smoke", "off", "Fire"}) {
        PebEmitter e;
        if (!std::strcmp(name, "off")) e.editor_settings.hidden = 1;
        e.psb = emitter(2);
        e.psb.header_size = 0x70425350;
        std::strcpy(reinterpret_cast<char*>(e.name_raw.data()), name);
        std::strcpy(reinterpret_cast<char*>(e.parent_raw.data()), "NULL");
        e.transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 3, 4, 5, 1};
        f.emitters.push_back(e);
    }
    f.scene.timeline_frames = 500;
    f.scene.lights.resize(1);
    return f;
}

static void test_effect() {
    QTemporaryDir dir;
    const QString txt = dir.filePath("fx.txt");
    const std::string text = "EMITTERNAME: Smoke\r\nTRANSFORM: 1 0 0 0 0 1 0 0 0 0 1 0 0 2 0 1\r\n"
                             "EMITTERNAME: gone\r\nEMITTERNAME: smoke\r\nEMITTERNAME: fire\r\n";
    write(txt, text);
    write(dir.filePath("smoke.psb"), psb_write(emitter(1)));
    write(dir.filePath("fire.psb"), psb_write(emitter(3)));
    const auto fire = read(dir.filePath("fire.psb"));

    auto d = Document::open(txt);
    CHECK(d.emitters.size() == 4);
    CHECK(d.emitters[1]->missing);
    CHECK(d.emitters[0] == d.emitters[2]);  // the same .psb twice
    d.save(txt);
    CHECK(read(txt) == std::vector<uint8_t>(text.begin(), text.end()));

    // An edited emitter is saved with the effect; the others are left alone.
    d.emitters[0]->psb.life_var = 9;
    d.save(txt);
    CHECK(psb_parse(read(dir.filePath("smoke.psb"))).life_var == 9);
    CHECK(read(dir.filePath("fire.psb")) == fire);
    CHECK(!QFile::exists(dir.filePath("gone.psb")));

    // At a new place the effect is complete.
    CHECK(QDir(dir.path()).mkdir("new"));
    CHECK(d.emitterFilesFor(dir.filePath("copy.txt")).isEmpty());
    CHECK(d.emitterFilesFor(dir.filePath("new/copy.txt")) == (QStringList{"smoke.psb", "fire.psb"}));
    d.save(dir.filePath("new/copy.txt"));
    CHECK(read(dir.filePath("new/fire.psb")) == fire);
    CHECK(psb_parse(read(dir.filePath("new/smoke.psb"))).life_var == 9);
}

static void test_project() {
    QTemporaryDir dir;
    const QString peb = dir.filePath("thing.peb");
    write(peb, peb_write(project()));
    const auto before = read(peb);
    auto d = Document::open(peb);
    CHECK(d.isProject() && d.emitters.size() == 3 && d.emitters[1]->hidden);
    d.save(peb);
    CHECK(read(peb) == before);

    d.emitters[2]->psb.life_var = 7;
    d.emitters[2]->psb.textures.push_back("spark.tga");
    d.emitters[2]->psb.texture_uv_rects.push_back({0, 0, 0.5f, 0.5f});
    d.emitters[2]->texturesDirty = true;
    PsbAnimTrack t;
    t.keys.resize(1);
    d.emitters[0]->psb.anim_track = {t};
    d.emitters[0]->layoutDirty = true;
    d.effect.emitters[2].transform[13] = 8;
    d.save(peb);
    const auto p = peb_parse(read(peb));
    CHECK(p.emitters[2].psb.life_var == 7);
    CHECK(p.emitters[2].psb.textures.size() == 2);
    CHECK(p.emitters[2].transform[13] == 8);
    CHECK(p.emitters[0].psb.anim_track.size() == 1);
    CHECK(p.scene.timeline_frames == 500 && p.scene.lights.size() == 1);

    CHECK(d.exportGameFiles({}, false) == (QStringList{"smoke.psb", "Fire.psb", "thing.txt"}));
    CHECK(!QFile::exists(dir.filePath("smoke.psb")));
    d.exportGameFiles(dir.path());
    auto fx = Document::open(dir.filePath("thing.txt"));
    CHECK(fx.emitters.size() == 2);  // without the hidden one
    CHECK(!fx.emitters[1]->missing && fx.emitters[1]->psb.life_var == 7);
    CHECK(fx.effect.emitters[1].transform[13] == 8);

    auto twice = project();
    twice.emitters[2].name_raw = twice.emitters[0].name_raw;
    write(peb, peb_write(twice));
    bool threw = false;
    try { Document::open(peb).exportGameFiles({}, false); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
}

static void test_package() {
    QTemporaryDir dir;
    FrkPkgFile f;
    f.entries.resize(3);
    f.entries[0].set_name("thing.peb");
    f.entries[0].data = peb_write(project());
    f.entries[1].set_name("..\\up.x");
    f.entries[1].type = FrkPkgType::Model;
    f.entries[1].data = {'x', 'o', 'f'};
    f.entries[2].set_name("Glow.tga");
    f.entries[2].type = FrkPkgType::Texture;
    std::vector<uint8_t> tga(18 + 4, 0);
    tga[2] = 2; tga[12] = tga[14] = 1; tga[16] = 32; tga[17] = 8;
    tga[18] = 10; tga[19] = 20; tga[20] = 30; tga[21] = 40;  // BGRA
    f.entries[2].data = tga;
    const QString pkg = dir.filePath("a.pkg");
    write(pkg, frkpkg_write(f));
    const auto before = read(pkg);

    auto d = Document::open(pkg);
    CHECK(d.emitters.size() == 3);
    const QImage own = embeddedTexture(d.textures, "forkp\\textures\\glow.dds");
    CHECK(own.width() == 1 && own.pixelColor(0, 0) == QColor(30, 20, 10, 40));
    d.save(pkg);
    CHECK(read(pkg) == before);
    d.emitters[0]->psb.life_var = 5;
    d.save(pkg);
    CHECK(Document::open(pkg).emitters[0]->psb.life_var == 5);

    CHECK(QDir(dir.path()).mkdir("out"));
    CHECK(d.extractPackage(dir.filePath("out")) == (QStringList{"thing.peb", "up.x", "Glow.tga"}));
    CHECK(read(dir.filePath("out/up.x")).size() == 3);
    CHECK(!QFile::exists(dir.filePath("up.x")));
}

static void trigger(MainWindow& w, const QString& text) {
    for (auto* a : w.findChildren<QAction*>())
        if (a->text() == text) return a->trigger();
    CHECK(!"no such menu entry");
}

static QTreeWidgetItem* row(MainWindow& w, const QString& text, int n = 0) {
    const auto found = w.findChild<QTreeWidget*>()->findItems(text, Qt::MatchExactly | Qt::MatchRecursive);
    CHECK(found.size() > n);
    return found.value(n);
}

// Does something in the dialog that opens next.
template <class F> static void in_dialog(F f) {
    QTimer::singleShot(0, [f] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        CHECK(dialog);
        if (dialog) f(dialog);
    });
}

static void test_undo() {
    QTemporaryDir dir;
    PsbFile p = emitter(1);
    p.assets.push_back(p.assets[0]);
    p.assets[1].set_key("second.tga");
    p.forces.resize(2);
    p.forces[1].strength = 7;
    psb_relayout(p);
    const QString file = dir.filePath("a.psb");
    write(file, psb_write(p));
    const auto original = read(file);

    MainWindow w;
    CHECK(w.openFile(file));
    auto* stack = w.findChild<QUndoStack*>();
    auto save_is_original = [&] {
        trigger(w, "&Save");
        return read(file) == original;
    };

    // Saved in between, an undone change must still give back the old file.
    in_dialog([](QDialog* d) {
        d->findChild<QListWidget*>()->setCurrentRow(1);
        for (auto* b : d->findChildren<QPushButton*>())
            if (b->text() == "Remove") b->click();
        d->accept();
    });
    trigger(w, "Edit &Textures...");
    CHECK(stack->count() == 1);
    CHECK(!save_is_original());
    CHECK(psb_parse(read(file)).assets.size() == 1);
    CHECK(psb_parse(read(file)).forces.at(1).strength == 7);
    stack->undo();
    CHECK(w.isWindowModified());
    CHECK(save_is_original());
    CHECK(!w.isWindowModified());

    // Keys, and values in them, undo in one line.
    trigger(w, "Add &Keyframe");
    trigger(w, "Add &Keyframe");
    row(w, "Final Scale Max (*PFSCALE)", 1)->setText(1, "4");  // of the first key
    row(w, "Life Max (*PLIFEVAR)")->setText(1, "3 s");
    trigger(w, "Remove Last Keyframe");
    CHECK(!save_is_original());
    {
        const auto now = psb_parse(read(file));
        CHECK(now.life_var == 3 && now.anim_track.at(0).keys.size() == 1 && now.anim_track[0].keys[0].info.final_scale == 4);
        CHECK(now.forces.at(1).strength == 7);
    }
    const auto edited = read(file);
    while (stack->canUndo()) stack->undo();
    CHECK(save_is_original());
    while (stack->canRedo() && stack->index() < stack->count()) stack->redo();
    trigger(w, "&Save");
    CHECK(read(file) == edited);

    // Closing with changes asks.
    row(w, "Life Max (*PLIFEVAR)")->setText(1, "8");
    CHECK(w.isWindowModified());
    auto answer = [](QMessageBox::StandardButton b) {
        in_dialog([b](QDialog* d) { qobject_cast<QMessageBox*>(d)->button(b)->click(); });
    };
    answer(QMessageBox::Cancel);
    CHECK(!w.close());
    CHECK(read(file) == edited);
    answer(QMessageBox::Save);
    CHECK(w.close());
    CHECK(psb_parse(read(file)).life_var == 8);
}

static void test_undo_effect() {
    QTemporaryDir dir;
    write(dir.filePath("fx.txt"), std::string("EMITTERNAME: smoke\nLOOP: 1\n"));
    write(dir.filePath("smoke.psb"), psb_write(emitter(1)));
    write(dir.filePath("fire.psb"), psb_write(emitter(3)));
    const auto before = read(dir.filePath("fx.txt"));
    MainWindow w;
    CHECK(w.openFile(dir.filePath("fx.txt")));
    row(w, "Loop (LOOP)")->setText(1, "0");
    trigger(w, "Remove Last Emitter");
    auto* stack = w.findChild<QUndoStack*>();
    CHECK(stack->count() == 2);
    stack->undo();
    CHECK(row(w, "Loop (LOOP)")->text(1) == "0");
    stack->undo();
    CHECK(row(w, "Loop (LOOP)")->text(1) == "1");
    trigger(w, "&Save");
    CHECK(read(dir.filePath("fx.txt")) == before);
}

// A DDS that is cut short is refused with a message, not shown with what is there.
static void test_cut_texture() {
    std::vector<uint8_t> dds(128 + 8, 0);  // 4x4 DXT1: one block
    auto u32 = [&](size_t at, uint32_t v) { std::memcpy(dds.data() + at, &v, 4); };
    std::memcpy(dds.data(), "DDS ", 4);
    u32(4, 124);
    u32(8, 0x1007);
    u32(12, 4);
    u32(16, 4);
    u32(76, 32);
    u32(80, 4);
    std::memcpy(dds.data() + 84, "DXT1", 4);

    QTemporaryDir dir;
    CHECK(QDir(dir.path()).mkpath("res/forkp/textures/dds"));
    const QString file = dir.filePath("res/forkp/textures/dds/glow.dds");
    PsbFile p = psb_parse(psb_write(emitter(1)));
    auto info = [&] {
        TextureEditorDialog d(p, dir.path(), {});
        for (auto* l : d.findChildren<QLabel*>())
            if (l->text().contains("DXT") || l->text().contains("glow.dds")) return l->text();
        return QString();
    };
    write(file, dds);
    CHECK(info() == "4x4 DXT");
    dds.pop_back();
    write(file, dds);
    CHECK(info().startsWith("glow.dds cannot be shown. ") && info().contains("cut short"));
}

int main(int argc, char** argv) {
    // Not the user's settings.
    QTemporaryDir settings;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    QApplication app(argc, argv);
    app.setOrganizationName("LU-Rebuilt");
    app.setApplicationName("PsbEditorTests");
    test_undo();
    test_undo_effect();
    test_effect();
    test_project();
    test_package();
    test_cut_texture();
    if (argc > 1) {
        QFile list(argv[1]);
        CHECK(list.open(QIODevice::ReadOnly));
        int n = 0, exported = 0, refused = 0;
        QTemporaryDir dir;
        for (const QByteArray& line : list.readAll().split('\n')) {
            if (line.isEmpty()) continue;
            const QString path = QString::fromUtf8(line), out = dir.filePath("x." + QFileInfo(path).suffix().toLower());
            try {
                auto d = Document::open(path);
                if (d.isProject()) {
                    try { d.exportGameFiles({}, false); ++exported; } catch (const std::exception&) { ++refused; }
                }
                if (d.project.version == 114) { ++n; continue; }  // read only
                d.save(out);
                if (read(out) != read(path)) { ++failures; std::printf("DIFFERS %s\n", line.constData()); }
                ++n;
            } catch (const std::exception& e) {
                std::printf("%s: %s\n", line.constData(), e.what());
            }
        }
        std::printf("%d files opened and saved; %d projects can be exported, %d cannot\n", n, exported, refused);
    }
    std::printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
