#pragma once
// The open file and everything that belongs to it, without any user interface.

#include "forkparticle/effect/effect_types.h"
#include "forkparticle/peb/peb_types.h"
#include "forkparticle/pkg/frkpkg_types.h"
#include "forkparticle/psb/psb_types.h"

#include <QImage>
#include <QMap>
#include <QString>
#include <QStringList>

#include <memory>
#include <vector>

namespace psb_editor {

// Textures that come with the open file, by lower-case name without folder or extension.
using EmbeddedTextures = QMap<QString, QImage>;
QImage embeddedTexture(const EmbeddedTextures& textures, const QString& name);

struct EmitterDoc {
    lu::assets::PsbFile psb;
    std::vector<uint8_t> original;  // the .psb as read, to see whether it changed
    QString file;                   // where it was read from
    bool missing = false;           // the effect names it, but there is no such .psb
    bool hidden = false;            // switched off in a Particle Studio project
    bool layoutDirty = false;       // keys were added or removed
    bool texturesDirty = false;     // the texture lists were edited
};

struct Document {
    enum class Kind { Psb, Effect, Project, Package };

    Kind kind = Kind::Psb;
    QString path;
    // One per emitter. For an effect or project they line up with effect.emitters; two
    // entries of an effect that name the same .psb share one.
    std::vector<std::shared_ptr<EmitterDoc>> emitters;
    lu::assets::EffectFile effect;    // for a project: its names and transforms
    lu::assets::PebFile project;
    lu::assets::FrkPkgFile package;
    EmbeddedTextures textures;

    bool isEffect() const { return kind != Kind::Psb; }  // several emitters with transforms
    bool isProject() const { return kind == Kind::Project || kind == Kind::Package; }

    // Opens a .psb, an effect .txt, a .peb or a .pkg. Throws std::exception.
    static Document open(const QString& path);

    // Saves in the format it was opened as. For an effect this includes every .psb that was
    // changed; at a new place, all of them. An unedited file comes out byte for byte.
    void save(const QString& to);

    // The .psb files that saving an effect there writes besides the ones it came from.
    QStringList emitterFilesFor(const QString& to) const;

    // Writes the effect .txt and the .psb files the game needs for a project. Emitters
    // hidden in the project are left out. Returns the names of the files written, or with
    // `write` false, the files that would be.
    QStringList exportGameFiles(const QString& folder, bool write = true) const;

    // Writes every file of a package into the folder, without the padding.
    QStringList extractPackage(const QString& folder, bool write = true) const;

    // Read the .psb of an effect's emitter from the effect's folder.
    std::shared_ptr<EmitterDoc> loadEffectEmitter(const std::string& name) const;
};

} // namespace psb_editor
