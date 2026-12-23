#include "document.h"

#include "forkparticle/effect/effect_reader.h"
#include "forkparticle/effect/effect_writer.h"
#include "forkparticle/peb/peb_reader.h"
#include "forkparticle/peb/peb_writer.h"
#include "forkparticle/pkg/frkpkg_reader.h"
#include "forkparticle/pkg/frkpkg_writer.h"
#include "forkparticle/psb/psb_reader.h"
#include "forkparticle/psb/psb_writer.h"
#include "microsoft/tga/tga_reader.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace psb_editor {

using namespace lu::assets;

namespace {

std::vector<uint8_t> readFile(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) throw std::runtime_error("Could not open:\n" + path.toStdString());
    const QByteArray raw = f.readAll();
    return {raw.begin(), raw.end()};
}

// The old file stays until the new one is complete.
void writeFile(const QString& path, const std::vector<uint8_t>& data) {
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) ||
        f.write(reinterpret_cast<const char*>(data.data()), static_cast<qint64>(data.size())) != static_cast<qint64>(data.size()) ||
        !f.commit())
        throw std::runtime_error("Could not write:\n" + path.toStdString());
}

QString stem(const QString& name) {
    QString n = name;
    return QFileInfo(n.replace('\\', '/')).completeBaseName().toLower();
}

std::vector<uint8_t> psbBytes(EmitterDoc& e) {
    if (e.texturesDirty && psb_apply_texture_views(e.psb)) e.layoutDirty = true;
    e.texturesDirty = false;
    if (e.layoutDirty) psb_relayout(e.psb);
    e.layoutDirty = false;
    return psb_write(e.psb);
}

void loadProject(Document& d, const std::vector<uint8_t>& data) {
    d.project = peb_parse(data);
    d.effect = peb_to_effect(d.project);
    for (const auto& e : d.project.emitters) {
        auto doc = std::make_shared<EmitterDoc>();
        doc->psb = e.psb;
        // Show and play the path as the export makes it.
        if (e.psb.path_flags) doc->psb.path_curve = peb_to_psb(e).path_curve;
        doc->hidden = e.hidden();
        d.emitters.push_back(std::move(doc));
    }
}

// The project with the edits in it.
PebFile editedProject(const Document& d) {
    PebFile out = d.project;
    for (size_t i = 0; i < out.emitters.size(); ++i) {
        PebEmitter& e = out.emitters[i];
        EmitterDoc doc = *d.emitters[i];
        if (doc.texturesDirty && psb_apply_texture_views(doc.psb)) doc.layoutDirty = true;
        doc.psb.path_curve.reset();  // a project keeps the control points instead
        e.psb = std::move(doc.psb);
        std::copy(std::begin(d.effect.emitters[i].transform), std::end(d.effect.emitters[i].transform), e.transform.begin());
        if (doc.layoutDirty) peb_relayout(e);
    }
    return out;
}

} // namespace

QImage embeddedTexture(const EmbeddedTextures& textures, const QString& name) {
    return textures.value(stem(name));
}

std::shared_ptr<EmitterDoc> Document::loadEffectEmitter(const std::string& name) const {
    auto doc = std::make_shared<EmitterDoc>();
    const QDir dir = QFileInfo(path).absoluteDir();
    const QString want = QString::fromStdString(name) + ".psb";
    // The client's files are lower case; the names in an effect often are not.
    for (const QString& f : dir.entryList(QDir::Files))
        if (f == want || (doc->file.isEmpty() && f.compare(want, Qt::CaseInsensitive) == 0)) doc->file = dir.filePath(f);
    try {
        if (doc->file.isEmpty()) throw std::runtime_error("no such file");
        for (const auto& e : emitters)
            if (e->file == doc->file && !e->missing) return e;
        doc->original = readFile(doc->file);
        doc->psb = psb_parse(doc->original);
    } catch (const std::exception&) {
        doc->missing = true;
    }
    return doc;
}

Document Document::open(const QString& path) {
    Document d;
    d.path = path;
    const auto data = readFile(path);
    if (path.endsWith(".txt", Qt::CaseInsensitive)) {
        d.kind = Kind::Effect;
        d.effect = effect_parse(std::string(data.begin(), data.end()));
        if (d.effect.emitters.empty()) throw std::runtime_error("No emitters found in effect file.");
        for (const auto& e : d.effect.emitters) d.emitters.push_back(d.loadEffectEmitter(e.name));
    } else if (path.endsWith(".peb", Qt::CaseInsensitive)) {
        d.kind = Kind::Project;
        loadProject(d, data);
    } else if (path.endsWith(".pkg", Qt::CaseInsensitive)) {
        d.kind = Kind::Package;
        d.package = frkpkg_parse(data);
        bool found = false;
        for (const auto& e : d.package.entries) {
            if (e.type == FrkPkgType::Peb && !found) {
                loadProject(d, e.data);
                found = true;
            } else if (e.type == FrkPkgType::Texture) {
                try {
                    const TgaImage t = tga_load(e.data);
                    if (t.channels == 4)
                        d.textures[stem(QString::fromStdString(e.name()))] =
                            QImage(t.pixel_data.data(), t.width, t.height, t.width * 4, QImage::Format_RGBA8888).copy();
                } catch (const std::exception&) {
                    // Falls back to the client's texture of that name.
                }
            }
        }
        if (!found) throw std::runtime_error("The package has no .peb project in it.");
    } else {
        auto doc = std::make_shared<EmitterDoc>();
        doc->file = path;
        doc->original = data;
        doc->psb = psb_parse(data);
        d.emitters.push_back(std::move(doc));
    }
    return d;
}

QStringList Document::emitterFilesFor(const QString& to) const {
    QStringList names;
    if (kind != Kind::Effect || QFileInfo(to).absoluteDir() == QFileInfo(path).absoluteDir()) return names;
    for (const auto& e : emitters)
        if (const QString name = QFileInfo(e->file).fileName(); !e->missing && !names.contains(name)) names << name;
    return names;
}

void Document::save(const QString& to) {
    switch (kind) {
        case Kind::Psb:
            writeFile(to, psbBytes(*emitters[0]));
            break;
        case Kind::Effect: {
            const QDir dir = QFileInfo(to).absoluteDir();
            const bool moved = dir != QFileInfo(path).absoluteDir();
            // Build everything first, so a bad emitter does not leave half an effect.
            std::vector<std::pair<EmitterDoc*, std::vector<uint8_t>>> files;
            for (const auto& e : emitters) {
                if (e->missing || std::any_of(files.begin(), files.end(), [&](const auto& f) { return f.first == e.get(); })) continue;
                auto bytes = psbBytes(*e);
                if (moved || bytes != e->original) files.emplace_back(e.get(), std::move(bytes));
            }
            const std::string text = effect_write(effect);
            for (auto& [e, bytes] : files) {
                const QString file = dir.filePath(QFileInfo(e->file).fileName());
                writeFile(file, bytes);
                e->file = file;
                e->original = std::move(bytes);
            }
            writeFile(to, {text.begin(), text.end()});
            break;
        }
        case Kind::Project:
            writeFile(to, peb_write(editedProject(*this)));
            break;
        case Kind::Package: {
            FrkPkgFile out = package;
            for (auto& e : out.entries)
                if (e.type == FrkPkgType::Peb) {
                    e.data = peb_write(editedProject(*this));
                    break;
                }
            writeFile(to, frkpkg_write(out));
            break;
        }
    }
    path = to;
}

QStringList Document::exportGameFiles(const QString& folder, bool write) const {
    const PebFile edited = editedProject(*this);
    PebFile shown = edited;
    std::erase_if(shown.emitters, [](const PebEmitter& e) { return e.hidden(); });
    if (shown.emitters.empty()) throw std::runtime_error("There is nothing to export: the project shows no emitters.");

    const QDir dir(folder);
    std::vector<std::pair<QString, std::vector<uint8_t>>> files;
    for (const auto& e : shown.emitters) {
        const QString name = QString::fromStdString(e.name());
        if (name.isEmpty() || name.contains('/') || name.contains('\\'))
            throw std::runtime_error("An emitter's name cannot be used as a file name: \"" + e.name() + "\"");
        const QString file = name + ".psb";
        for (const auto& [other, bytes] : files)
            if (other.compare(file, Qt::CaseInsensitive) == 0)
                throw std::runtime_error("Two emitters are called \"" + e.name() + "\". The game tells them apart by name.");
        files.emplace_back(file, psb_write(peb_to_psb(e)));
    }
    const std::string text = effect_write(peb_to_effect(shown));
    files.emplace_back(QFileInfo(path).completeBaseName() + ".txt", std::vector<uint8_t>(text.begin(), text.end()));

    QStringList names;
    for (const auto& [name, bytes] : files) {
        if (write) writeFile(dir.filePath(name), bytes);
        names << name;
    }
    return names;
}

QStringList Document::extractPackage(const QString& folder, bool write) const {
    const QDir dir(folder);
    QStringList names;
    for (const auto& e : package.entries) {
        // Only the name: a package must not write outside the folder.
        const QString name = QFileInfo(QString::fromStdString(e.name()).replace('\\', '/')).fileName();
        if (name.isEmpty() || name == "." || name == "..") throw std::runtime_error("The package has a file without a usable name.");
        if (write) writeFile(dir.filePath(name), e.file());
        names << name;
    }
    return names;
}

} // namespace psb_editor
