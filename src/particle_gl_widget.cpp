#include "particle_gl_widget.h"

#include <QOpenGLFunctions>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <cmath>
#include <algorithm>
#include <cstring>

using lu::assets::psb_lerp_color;
using lu::assets::psb_lerp_size;
using lu::assets::psb_texture_index;
using lu::assets::PSB_DEG_TO_RAD;
static constexpr float DEG_TO_RAD = PSB_DEG_TO_RAD;

namespace psb_editor {

ParticleGLWidget::ParticleGLWidget(QWidget* parent)
    : QOpenGLWidget(parent)
{
    setMinimumSize(300, 300);
    setFocusPolicy(Qt::StrongFocus);
    connect(&tickTimer_, &QTimer::timeout, this, &ParticleGLWidget::tick);
}

void ParticleGLWidget::clearTextures() {
    makeCurrent();
    for (auto& [name, id] : textures_)
        if (id) glDeleteTextures(1, &id);
    doneCurrent();
    textures_.clear();
    for (auto& em : emitters_) {
        em.textureId = 0;
        em.hasTexture = false;
    }
}

void ParticleGLWidget::clearEmitters() {
    clearTextures();
    sim_ = {};  // points into emitters_
    left_.clear();
    emitters_.clear();
}

void ParticleGLWidget::loadEmitter(const lu::assets::PsbFile& psb) {
    clearEmitters();
    EmitterInstance em;
    em.psb = psb;
    float id[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    std::memcpy(em.transform, id, sizeof(id));
    emitters_.push_back(std::move(em));
    loaded_ = true;
    totalTime_ = 0.0f;
    clock_ = {};
    isEffect_ = false;
    sim_ = makeSim();
    left_.clear();
    makeCurrent();
    loadTextureForEmitter(emitters_[0]);
    doneCurrent();
    elapsed_.restart();
    setPlaying(true);
    update();
}

void ParticleGLWidget::loadEffect(const lu::assets::EffectFile& effect,
                                  const std::vector<const lu::assets::PsbFile*>& psbs,
                                  bool resetCamera) {
    clearEmitters();
    for (size_t i = 0; i < effect.emitters.size(); ++i) {
        const auto& ee = effect.emitters[i];
        if (i >= psbs.size() || !psbs[i]) continue;
        EmitterInstance em;
        em.psb = *psbs[i];
        std::memcpy(em.transform, ee.transform, sizeof(ee.transform));
        em.name = ee.name;
        em.time = ee.time;
        // The client loads a .psb only for a line starting "EMITTERNAME: ".
        em.disabled = !ee.loaded;
        em.facing = ee.facing;
        em.trail = ee.trail;
        em.loop = ee.loop;
        em.rot = ee.rot;
        em.ds = ee.ds;
        em.se = ee.se;
        em.mt = ee.mt;
        em.rsx = ee.rsx;
        em.dist = ee.dist;
        em.dmin = ee.dmin;
        emitters_.push_back(std::move(em));
    }
    loaded_ = !emitters_.empty();
    if (!loaded_) { update(); return; }
    totalTime_ = 0.0f;
    clock_ = {};
    isEffect_ = true;
    sim_ = makeSim();
    left_.clear();
    makeCurrent();
    for (auto& em : emitters_) loadTextureForEmitter(em);
    doneCurrent();
    elapsed_.restart();
    // Auto-frame all emitters on first load only
    if (resetCamera) frameAllEmitters();
    setPlaying(true);
    update();
}

void ParticleGLWidget::setClientRoot(const QString& root) {
    clientRoot_ = root;
    if (loaded_) {
        clearTextures();
        makeCurrent();
        for (auto& em : emitters_) loadTextureForEmitter(em);
        doneCurrent();
    }
}

void ParticleGLWidget::setPlaying(bool playing) {
    playing_ = playing;
    if (playing) { elapsed_.restart(); tickTimer_.start(16); }
    else tickTimer_.stop();
}

// ── Texture loading (unchanged logic) ────────────────────────────────────────

void ParticleGLWidget::loadTextureForEmitter(EmitterInstance& em) {
    em.textureId = 0;
    em.hasTexture = false;
    if (em.psb.textures.empty()) return;

    QString texName = QString::fromStdString(em.psb.textures[0]);
    if (auto known = textures_.find(texName); known != textures_.end()) {
        em.textureId = known->second;
        em.hasTexture = em.textureId != 0;
        return;
    }
    const QString key = texName;
    struct Remember {  // whatever comes of it, also "not found"
        std::map<QString, GLuint>& all;
        const QString& key;
        EmitterInstance& em;
        ~Remember() { all[key] = em.hasTexture ? em.textureId : 0; }
    } remember{textures_, key, em};

    if (const QImage own = embeddedTexture(embedded_, texName); !own.isNull()) {
        glGenTextures(1, &em.textureId);
        glBindTexture(GL_TEXTURE_2D, em.textureId);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, own.width(), own.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, own.constBits());
        glBindTexture(GL_TEXTURE_2D, 0);
        em.hasTexture = true;
        return;
    }
    if (clientRoot_.isEmpty()) return;
    texName.replace('\\', '/');
    QString baseName = QFileInfo(texName).completeBaseName();
    QStringList candidates = { texName };
    if (texName.endsWith(".tga", Qt::CaseInsensitive))
        candidates << texName.left(texName.size() - 4) + ".dds";
    candidates << "forkp/textures/dds/" + baseName + ".dds";
    // The client's files are lower case; the names in a .psb often are not.
    candidates << "forkp/textures/dds/" + baseName.toLower() + ".dds";

    QStringList tryPaths;
    for (const auto& cand : candidates) {
        tryPaths << clientRoot_ + "/res/" + cand;
        tryPaths << clientRoot_ + "/" + cand;
        tryPaths << clientRoot_ + "/client/res/" + cand;
    }

    for (const auto& path : tryPaths) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) continue;
        QByteArray raw = f.readAll();
        auto* data = reinterpret_cast<const uint8_t*>(raw.constData());
        if (raw.size() < 4 || data[0] != 'D' || data[1] != 'D' || data[2] != 'S') continue;
        try {
            auto dds = lu::assets::dds_parse_header({data, static_cast<size_t>(raw.size())});
            lu::assets::dds_require_complete(dds);
            glGenTextures(1, &em.textureId);
            glBindTexture(GL_TEXTURE_2D, em.textureId);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            const uint8_t* pixels = data + dds.data_offset;
            size_t pixelSize = raw.size() - dds.data_offset;
            if (dds.is_compressed) {
                GLenum glFormat = 0;
                if (dds.four_cc == lu::assets::FOURCC_DXT1) glFormat = 0x83F1;
                else if (dds.four_cc == lu::assets::FOURCC_DXT3) glFormat = 0x83F2;
                else if (dds.four_cc == lu::assets::FOURCC_DXT5) glFormat = 0x83F3;
                if (glFormat) {
                    uint32_t bs = (glFormat == 0x83F1) ? 8 : 16;
                    uint32_t sz = ((dds.width+3)/4)*((dds.height+3)/4)*bs;
                    if (sz <= pixelSize) {
                        typedef void(*FN)(GLenum,GLint,GLenum,GLsizei,GLsizei,GLint,GLsizei,const void*);
                        auto fn = reinterpret_cast<FN>(context()->getProcAddress("glCompressedTexImage2D"));
                        if (fn) { fn(GL_TEXTURE_2D,0,glFormat,dds.width,dds.height,0,sz,pixels); em.hasTexture=true; }
                    }
                }
            } else if (pixelSize >= dds.width*dds.height*4) {
                glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,dds.width,dds.height,0,GL_BGRA,GL_UNSIGNED_BYTE,pixels);
                em.hasTexture = true;
            }
            glBindTexture(GL_TEXTURE_2D, 0);
            if (!em.hasTexture) glDeleteTextures(1, &em.textureId);
        } catch (const std::exception& e) {
            emit textureProblem(QFileInfo(path).fileName() + " cannot be shown. " + e.what());
            break;
        }
        if (em.hasTexture) break;
    }
}

// ── Simulation: lu-assets' PsbEffectSim does it by the client's rules ───────

lu::assets::PsbEffectSim ParticleGLWidget::makeSim() const {
    lu::assets::PsbEffectSim sim;
    for (const auto& em : emitters_) {
        lu::assets::PsbEffectSource s;
        s.name = em.name;
        s.psb = em.disabled ? nullptr : &em.psb;
        std::copy(em.transform, em.transform + 16, s.transform.begin());
        s.sub = em.se > 0;
        s.loop = em.loop > 0;
        s.rsx = em.rsx > 0;
        // FACING < 0: the .psb's own facing is not used
        s.mode = em.facing >= 0 ? lu::assets::decode_particle_mode(em.psb.flags)
                                : lu::assets::ParticleMode::Billboard;
        s.dist = em.dist;
        s.dmin = em.dmin;
        sim.sources.push_back(std::move(s));
    }
    sim.start();
    return sim;
}

void ParticleGLWidget::setForceLoop(bool loop) {
    forceLoop_ = loop;
    if (loop) sim_.start();  // bring back what has ended
}

lu::assets::PsbCamera ParticleGLWidget::camera() const {
    // The rows of paintGL's view rotation: right, up and back.
    const float a = -orbitPitch_ * DEG_TO_RAD, b = -orbitYaw_ * DEG_TO_RAD;
    const float ca = std::cos(a), sa = std::sin(a), cb = std::cos(b), sb = std::sin(b);
    const float right[3] = {cb, 0, sb}, up[3] = {sa * sb, ca, -sa * cb}, back[3] = {-ca * sb, sa, ca * cb};
    const float pan[3] = {panX_, panY_, panZ_};
    lu::assets::PsbCamera c;
    for (int k = 0; k < 3; ++k) {
        c.right[k] = right[k];
        c.up[k] = up[k];
        c.look[k] = -back[k];
        c.place[k] = pan[k] + back[k] * zoom_;
    }
    return c;
}

void ParticleGLWidget::tick() {
    if (!loaded_ || !playing_) return;
    const float seconds = elapsed_.restart() / 1000.0f * playbackSpeed_;
    clock_.advance(seconds);
    totalTime_ += seconds;

    // Emitter motion preview: as if attached to an object that orbits and bobs
    object_ = kStill;
    if (emitterMotion_) {
        const float angle = totalTime_ * 1.5f, c = std::cos(angle), s = std::sin(angle);
        object_ = {c, 0, s, 0, 0, 1, 0, 0, -s, 0, c, 0, 3.0f * c, std::sin(totalTime_ * 2.0f), 3.0f * s, 1};
    }

    // Edits in the tree take effect at once.
    for (size_t i = 0; i < emitters_.size() && i < sim_.sources.size(); ++i) {
        const auto& em = emitters_[i];
        sim_.sources[i].mode = em.facing >= 0 ? lu::assets::decode_particle_mode(em.psb.flags)
                                              : lu::assets::ParticleMode::Billboard;
        for (auto& r : sim_.running)
            if (r.source == i) r.emitter.mode = sim_.sources[i].mode;
    }
    sim_.forceLoop = forceLoop_;
    sim_.emissionScale = emissionScale_;

    // The camera, in the effect's space.
    const auto cam = camera();
    float local[3] = {};
    for (int k = 0; k < 3; ++k)
        for (int n = 0; n < 3; ++n) local[k] += object_[k * 4 + n] * (cam.place[n] - object_[12 + n]);
    sim_.update(clock_, isEffect_ ? local : nullptr, rng_);

    std::map<std::pair<uint32_t, uint32_t>, Matrix> left;
    for (const auto& r : sim_.running) {
        const auto& em = emitters_[r.source];
        if (em.trail == 0) continue;
        for (const auto& p : r.emitter.particles) {
            if (p.maxLife < em.time) continue;
            const auto key = std::make_pair(r.id, p.id);
            const auto it = left_.find(key);
            left[key] = it != left_.end() ? it->second : object_;
        }
    }
    left_ = std::move(left);
    update();
}

// ── OpenGL ───────────────────────────────────────────────────────────────────

void ParticleGLWidget::initializeGL() {
    glClearColor(0.12f, 0.12f, 0.15f, 1.0f);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_POINT_SMOOTH);
}

void ParticleGLWidget::resizeGL(int w, int h) {
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    float aspect = h > 0 ? static_cast<float>(w) / h : 1.0f;
    float fov = 45.0f * DEG_TO_RAD;
    float f = 1.0f / std::tan(fov * 0.5f);
    float n = 0.1f, fa = 10000.0f;
    GLfloat proj[16] = {};
    proj[0] = f/aspect; proj[5] = f;
    proj[10] = (fa+n)/(n-fa); proj[11] = -1.0f;
    proj[14] = 2.0f*fa*n/(n-fa);
    glLoadMatrixf(proj);
}

void ParticleGLWidget::paintGL() {
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0, 0, -zoom_);
    glRotatef(-orbitPitch_, 1, 0, 0);
    glRotatef(-orbitYaw_, 0, 1, 0);
    glTranslatef(-panX_, -panY_, -panZ_);

    // Grid + axes
    if (showGrid_) {
        glDisable(GL_BLEND);
        const int gridStep = zoom_ > 600.0f ? 100 : zoom_ > 60.0f ? 10 : 1;
        const int gridSize = std::max(5, static_cast<int>(zoom_ * 0.5f) / gridStep) * gridStep;
        glBegin(GL_LINES);
        glColor4f(0.3f, 0.3f, 0.3f, 0.5f);
        for (int i = -gridSize; i <= gridSize; i += gridStep) {
            glVertex3f(float(i),0,float(-gridSize)); glVertex3f(float(i),0,float(gridSize));
            glVertex3f(float(-gridSize),0,float(i)); glVertex3f(float(gridSize),0,float(i));
        }
        glColor3f(1,0,0); glVertex3f(0,0,0); glVertex3f(1,0,0);
        glColor3f(0,1,0); glVertex3f(0,0,0); glVertex3f(0,1,0);
        glColor3f(0,0,1); glVertex3f(0,0,0); glVertex3f(0,0,1);
        glEnd();
    }

    if (!loaded_) return;

    // SE: extract emitter scale for particles that inherit it
    // DS: sort emitters by priority before rendering
    // Build render order (PRIO sorting)
    std::vector<size_t> renderOrder(sim_.running.size());
    for (size_t i = 0; i < renderOrder.size(); ++i) renderOrder[i] = i;
    std::stable_sort(renderOrder.begin(), renderOrder.end(), [this](size_t a, size_t b) {
        // Lower blend modes render first (background)
        return emitters_[sim_.running[a].source].psb.blend_mode < emitters_[sim_.running[b].source].psb.blend_mode;
    });

    const lu::assets::PsbCamera camera = this->camera();
    const float camX = camera.place[0], camY = camera.place[1], camZ = camera.place[2];
    // A matrix with another object's rotation left out, for ROT 0
    auto placed = [](const Matrix& object, bool turns) {
        if (turns) return object;
        Matrix m = kStill;
        std::copy(object.begin() + 12, object.end(), m.begin() + 12);
        return m;
    };
    auto turn = [](const Matrix& m, float x, float y, float z, float w) {
        return std::array<float, 3>{m[0] * x + m[4] * y + m[8] * z + m[12] * w,
                                    m[1] * x + m[5] * y + m[9] * z + m[13] * w,
                                    m[2] * x + m[6] * y + m[10] * z + m[14] * w};
    };

    for (size_t ei : renderOrder) {
        const auto& run = sim_.running[ei];
        const auto& em = emitters_[run.source];
        const auto& psb = em.psb;
        const auto& particles = run.emitter.particles;
        if (!run.visible || run.fade.alpha <= 0.0f || particles.empty()) continue;

        // The values now: the animation track can change them
        const lu::assets::PsbEmitterInfo& info = run.emitter.info(psb);

        // Blend mode: LU maps *EBLENDMODE to a render batch (sub_01092380) and each batch
        // has its own NiAlphaProperty (ParticleSubmitBuffer, sub_010c7a80). Depth test is on
        // and depth write off in every batch except the alpha-tested one.
        glEnable(GL_BLEND);
        glDisable(GL_ALPHA_TEST);
        glDepthMask(GL_FALSE);
        switch (psb.blend_mode) {
            case 1:  // batch 1: ONE / ONE
                glBlendFunc(GL_ONE, GL_ONE);
                break;
            case 6:  // batch 2: SRCALPHA / ONE
                glBlendFunc(GL_SRC_ALPHA, GL_ONE);
                break;
            case 4:  // batch 3: alpha blend, alpha test > 127, depth write on
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glEnable(GL_ALPHA_TEST);
                glAlphaFunc(GL_GREATER, 127.0f / 255.0f);
                glDepthMask(GL_TRUE);
                break;
            default:  // 0, 3, 5 (batch 0) and 2 (batch 4): SRCALPHA / INVSRCALPHA
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }

        if (em.hasTexture) {
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, em.textureId);
        }

        // DS: sort particles back-to-front by camera distance
        std::vector<size_t> particleOrder(particles.size());
        for (size_t i = 0; i < particles.size(); ++i) particleOrder[i] = i;
        if (em.ds != 0) {
            std::sort(particleOrder.begin(), particleOrder.end(),
                [&](size_t a, size_t b) {
                    const auto& pa = particles[a];
                    const auto& pb = particles[b];
                    float da = (pa.x-camX)*(pa.x-camX) + (pa.y-camY)*(pa.y-camY) + (pa.z-camZ)*(pa.z-camZ);
                    float db = (pb.x-camX)*(pb.x-camX) + (pb.y-camY)*(pb.y-camY) + (pb.z-camZ)*(pb.z-camZ);
                    return da > db; // far first
                });
        }

        const bool rectangle = lu::assets::psb_is_rectangle(psb);

        for (size_t pi : particleOrder) {
            auto p = particles[pi];
            // Out of the effect's space, by the object it is attached to
            const auto left = left_.find({run.id, p.id});
            const Matrix object = placed(left != left_.end() ? left->second : object_, em.rot > 0);
            const auto place = turn(object, p.x, p.y, p.z, 1), velocity = turn(object, p.vx, p.vy, p.vz, 0);
            p.x = place[0]; p.y = place[1]; p.z = place[2];
            p.vx = velocity[0]; p.vy = velocity[1]; p.vz = velocity[2];
            Matrix emitter = kStill;
            for (int k = 0; k < 4; ++k) {
                const float* a = &run.transform[k * 4];
                const auto axis = turn(object, a[0], a[1], a[2], k == 3 ? 1.0f : 0.0f);
                std::copy(axis.begin(), axis.end(), emitter.begin() + k * 4);
            }
            float t = p.maxLife > 0.0f ? p.shownAge / p.maxLife : 0.0f;
            auto c = psb_lerp_color(info, t);
            float sz = psb_lerp_size(p, info, t);

            // A track key has its own texture list; the file's is the edited view.
            const bool tracked = run.emitter.trackInfo.has_value();
            const int frames = static_cast<int>(tracked ? info.assets.size() : psb.texture_uv_rects.size());
            const int texIdx = psb_texture_index(info, p, frames);
            float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
            if (em.hasTexture && texIdx < frames) {
                if (tracked) {
                    const auto& cell = info.assets[texIdx].uv;
                    u0 = cell[0]; v0 = cell[1]; u1 = cell[2]; v1 = cell[3];
                } else {
                    const auto& cell = psb.texture_uv_rects[texIdx];
                    u0 = cell.u_min; v0 = cell.v_min; u1 = cell.u_max; v1 = cell.v_max;
                }
            }

            const float fade = run.fade.alpha;
            glColor4f(c.r * fade, c.g * fade, c.b * fade, c.a * fade);

            float corner[4][3];
            lu::assets::psb_sprite_corners(p, info, run.emitter.mode, rectangle, sz, emitter.data(),
                                           object.data(), camera, corner);
            const float uv[4][2] = {{u0, v0}, {u0, v1}, {u1, v0}, {u1, v1}};
            glBegin(GL_QUADS);
            for (int k : {0, 1, 3, 2}) {
                if (em.hasTexture) glTexCoord2fv(uv[k]);
                glVertex3fv(corner[k]);
            }
            glEnd();
        }

        if (em.hasTexture) {
            glBindTexture(GL_TEXTURE_2D, 0);
            glDisable(GL_TEXTURE_2D);
        }

        glDepthMask(GL_TRUE);
        glDisable(GL_ALPHA_TEST);
    }
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

void ParticleGLWidget::mousePressEvent(QMouseEvent* e) { lastMouse_ = e->pos(); }
void ParticleGLWidget::mouseMoveEvent(QMouseEvent* e) {
    int dx = e->pos().x() - lastMouse_.x();
    int dy = e->pos().y() - lastMouse_.y();
    lastMouse_ = e->pos();
    if (e->buttons() & Qt::LeftButton) {
        // Orbit camera
        orbitYaw_ += dx * 0.5f;
        orbitPitch_ += dy * 0.5f;
        orbitPitch_ = std::clamp(orbitPitch_, -89.0f, 89.0f);
        update();
    } else if (e->buttons() & Qt::MiddleButton) {
        // Pan camera — move in screen-space plane
        float panSpeed = zoom_ * 0.003f;
        float yawRad = orbitYaw_ * DEG_TO_RAD;
        float pitchRad = orbitPitch_ * DEG_TO_RAD;

        // Right vector in world space
        float rx = std::cos(yawRad);
        float rz = -std::sin(yawRad);

        // Up vector in world space (simplified)
        float ux = std::sin(yawRad) * std::sin(pitchRad);
        float uy = std::cos(pitchRad);
        float uz = std::cos(yawRad) * std::sin(pitchRad);

        panX_ -= (rx * dx + ux * dy) * panSpeed;
        panY_ -= (         uy * dy) * panSpeed;
        panZ_ -= (rz * dx + uz * dy) * panSpeed;
        update();
    } else if (e->buttons() & Qt::RightButton) {
        // Zoom with right-drag (vertical)
        zoom_ -= dy * zoom_ * 0.005f;
        zoom_ = std::clamp(zoom_, 0.1f, 5000.0f);
        update();
    }
}
void ParticleGLWidget::wheelEvent(QWheelEvent* e) {
    // Smooth zoom — proportional to current distance
    float factor = 1.0f - e->angleDelta().y() * 0.001f;
    zoom_ *= factor;
    zoom_ = std::clamp(zoom_, 0.1f, 5000.0f);
    update();
}

void ParticleGLWidget::frameAllEmitters() {
    if (emitters_.empty()) return;

    // Bounding box of the emitters, and of the sprites they show in the first 2 s
    float minX = 1e9f, minY = 1e9f, minZ = 1e9f;
    float maxX = -1e9f, maxY = -1e9f, maxZ = -1e9f;
    auto add = [&](float x, float y, float z, float r) {
        minX = std::min(minX, x - r); maxX = std::max(maxX, x + r);
        minY = std::min(minY, y - r); maxY = std::max(maxY, y + r);
        minZ = std::min(minZ, z - r); maxZ = std::max(maxZ, z + r);
    };
    lu::assets::PsbEffectSim trial = makeSim();
    lu::assets::PsbClock clock;
    std::mt19937 rng(1);
    for (const auto& r : trial.running) add(r.transform[12], r.transform[13], r.transform[14], 0.0f);
    for (int i = 0; i < 40; ++i) {
        clock.advance(0.05f);
        trial.update(clock, nullptr, rng);
        for (const auto& r : trial.running) {
            const auto& info = r.emitter.info(*trial.sources[r.source].psb);
            const float scale = std::max(std::abs(info.scale[0]), std::abs(info.scale[1]));
            for (const auto& p : r.emitter.particles) {
                const float t = p.maxLife > 0.0f ? p.shownAge / p.maxLife : 0.0f;
                if (psb_lerp_color(info, t).a < 0.05f) continue;  // can't be seen
                add(p.x, p.y, p.z, std::abs(psb_lerp_size(p, info, t)) * scale);
            }
        }
    }
    if (minX > maxX) add(0, 0, 0, 1);

    // Center pan on the midpoint
    panX_ = (minX + maxX) * 0.5f;
    panY_ = (minY + maxY) * 0.5f;
    panZ_ = (minZ + maxZ) * 0.5f;

    // Set zoom to fit the bounding box with some margin
    float extent = std::max({maxX - minX, maxY - minY, maxZ - minZ, 2.0f});
    zoom_ = extent * 1.5f;
    // An emitter is not drawn from further away than its DIST: start nearer than that.
    float reach = 0.0f;
    for (const auto& em : emitters_)
        if (!em.disabled) reach = std::max(reach, em.dist);
    if (reach > 0.0f) zoom_ = std::min(zoom_, reach * 0.8f);
    zoom_ = std::clamp(zoom_, 1.0f, 5000.0f);

    update();
}

} // namespace psb_editor
