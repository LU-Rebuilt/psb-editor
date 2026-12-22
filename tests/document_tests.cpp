// Tests for opening, saving and exporting.
//
//   psb_editor_tests                      made-up files
//   psb_editor_tests <list of paths>      also opens and saves every listed file: an unedited
//                                         file must come out byte for byte

#include "document.h"

#include "forkparticle/peb/peb_reader.h"
#include "forkparticle/peb/peb_writer.h"
#include "forkparticle/pkg/frkpkg_writer.h"
#include "forkparticle/psb/psb_reader.h"
#include "forkparticle/psb/psb_writer.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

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
        e.editor_settings.assign(0x1f9, 0);
        if (!std::strcmp(name, "off")) e.editor_settings[0x1d8] = 1;
        e.psb = emitter(2);
        e.psb.header_size = 0x70425350;
        std::strcpy(reinterpret_cast<char*>(e.name_raw.data()), name);
        std::strcpy(reinterpret_cast<char*>(e.parent_raw.data()), "NULL");
        e.transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 3, 4, 5, 1};
        f.emitters.push_back(e);
    }
    f.scene.assign(40, 1);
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
    CHECK(p.scene == project().scene);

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

int main(int argc, char** argv) {
    test_effect();
    test_project();
    test_package();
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
