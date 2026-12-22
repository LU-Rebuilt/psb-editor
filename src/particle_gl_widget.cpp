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

void ParticleGLWidget::clearEmitters() {
    makeCurrent();
    for (auto& em : emitters_) {
        if (em.hasTexture) glDeleteTextures(1, &em.textureId);
    }
    doneCurrent();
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
    makeCurrent();
    loadTextureForEmitter(emitters_[0]);
    doneCurrent();
    elapsed_.restart();
    setPlaying(true);
    update();
}

void ParticleGLWidget::loadEffect(const lu::assets::EffectFile& effect,
                                    const QString& effectDir,
                                    bool resetCamera) {
    clearEmitters();
    for (const auto& ee : effect.emitters) {
        QString psbPath = effectDir + "/" + QString::fromStdString(ee.name) + ".psb";
        // The client's files are lower case; the names in an effect often are not.
        if (!QFileInfo::exists(psbPath))
            psbPath = effectDir + "/" + QString::fromStdString(ee.name).toLower() + ".psb";
        QFile f(psbPath);
        if (!f.open(QIODevice::ReadOnly)) continue;
        QByteArray raw = f.readAll();
        std::vector<uint8_t> data(raw.begin(), raw.end());
        EmitterInstance em;
        try {
            em.psb = lu::assets::psb_parse({data.data(), data.size()});
            em.originalData = std::move(data);
        } catch (...) { continue; }
        std::memcpy(em.transform, ee.transform, sizeof(ee.transform));
        std::memcpy(em.baseTransform, ee.transform, sizeof(ee.transform));
        std::memcpy(em.prevTransform, ee.transform, sizeof(ee.transform));
        em.time = ee.time;
        // The client loads a .psb only for a line starting "EMITTERNAME: ", and
        // does not create an emitter whose SE is set (lu-assets effect README).
        // Kept here (so the tree's indices line up) but never emits.
        em.disabled = !ee.loaded || ee.se > 0;
        em.facing = ee.facing;
        em.trail = ee.trail;
        em.loop = ee.loop;
        em.rot = ee.rot;
        em.ds = ee.ds;
        em.se = ee.se;
        em.mt = ee.mt;
        em.dist = ee.dist;
        em.dmin = ee.dmin;
        emitters_.push_back(std::move(em));
    }
    if (emitters_.empty()) return;
    loaded_ = true;
    totalTime_ = 0.0f;
    clock_ = {};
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
    if (em.hasTexture) { glDeleteTextures(1, &em.textureId); em.textureId = 0; em.hasTexture = false; }
    if (clientRoot_.isEmpty() || em.psb.textures.empty()) return;

    QString texName = QString::fromStdString(em.psb.textures[0]);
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
        } catch (...) {}
        if (em.hasTexture) break;
    }
}

// ── Simulation: lu-assets' PsbEmitter does it by the client's rules ─────────

void ParticleGLWidget::tick() {
    if (!loaded_ || !playing_) return;
    const float seconds = elapsed_.restart() / 1000.0f * playbackSpeed_;
    clock_.advance(seconds);
    totalTime_ += seconds;

    for (auto& em : emitters_) {
        std::memcpy(em.prevTransform, em.transform, sizeof(em.transform));
        std::memcpy(em.transform, em.baseTransform, sizeof(em.transform));

        // Emitter motion preview: as if attached to an object that orbits and bobs
        if (emitterMotion_) {
            const float angle = totalTime_ * 1.5f;
            const float c = std::cos(angle), s = std::sin(angle);
            if (em.rot > 0) {  // ROT: turn with that object
                for (int col = 0; col < 4; ++col) {
                    const float x = em.baseTransform[col * 4], z = em.baseTransform[col * 4 + 2];
                    em.transform[col * 4] = c * x - s * z;
                    em.transform[col * 4 + 2] = s * x + c * z;
                }
            }
            em.transform[12] += 3.0f * c;
            em.transform[13] += std::sin(totalTime_ * 2.0f);
            em.transform[14] += 3.0f * s;
        }

        // Particles follow the emitter, unless TRAIL detached them.
        const float dx = em.transform[12] - em.prevTransform[12];
        const float dy = em.transform[13] - em.prevTransform[13];
        const float dz = em.transform[14] - em.prevTransform[14];
        if (dx != 0 || dy != 0 || dz != 0) {
            for (auto& p : em.sim.particles) {
                if (em.trail != 0 && p.maxLife >= em.time) continue;
                p.x += dx;
                p.y += dy;
                p.z += dz;
            }
        }

        if (em.disabled) continue;
        em.sim.loop = forceLoop_ || em.loop != 0;
        em.sim.emissionScale = emissionScale_;
        if (em.sim.dead && em.sim.loop) em.sim.restart();
        em.sim.update(em.psb, em.transform, clock_, rng_);
    }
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
    std::vector<size_t> renderOrder(emitters_.size());
    for (size_t i = 0; i < emitters_.size(); ++i) renderOrder[i] = i;
    std::sort(renderOrder.begin(), renderOrder.end(), [this](size_t a, size_t b) {
        // Lower priority renders first (background)
        return emitters_[a].psb.blend_mode < emitters_[b].psb.blend_mode;
    });

    // Camera position in world space (for distance culling)
    float camYawR = orbitYaw_ * DEG_TO_RAD;
    float camPitchR = orbitPitch_ * DEG_TO_RAD;
    float camX = panX_ + zoom_ * std::sin(camYawR) * std::cos(camPitchR);
    float camY = panY_ + zoom_ * std::sin(camPitchR);
    float camZ = panZ_ + zoom_ * std::cos(camYawR) * std::cos(camPitchR);

    for (size_t ei : renderOrder) {
        const auto& em = emitters_[ei];
        const auto& psb = em.psb;

        // DIST/DMIN culling — skip emitter if camera is outside distance range
        if (em.dist > 0.0f || em.dmin > 0.0f) {
            float dx = camX - em.transform[12];
            float dy = camY - em.transform[13];
            float dz = camZ - em.transform[14];
            float distSq = dx*dx + dy*dy + dz*dz;
            if (em.dist > 0.0f && distSq > em.dist * em.dist) continue;
            if (em.dmin > 0.0f && distSq < em.dmin * em.dmin) continue;
        }

        // The values now: the animation track can change them
        const lu::assets::PsbEmitterInfo& info = em.sim.info(psb);
        const float emitterRotation = lu::assets::psb_emitter_rotation(info);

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
        std::vector<size_t> particleOrder(em.sim.particles.size());
        for (size_t i = 0; i < em.sim.particles.size(); ++i) particleOrder[i] = i;
        if (em.ds != 0) {
            std::sort(particleOrder.begin(), particleOrder.end(),
                [&](size_t a, size_t b) {
                    const auto& pa = em.sim.particles[a];
                    const auto& pb = em.sim.particles[b];
                    float da = (pa.x-camX)*(pa.x-camX) + (pa.y-camY)*(pa.y-camY) + (pa.z-camZ)*(pa.z-camZ);
                    float db = (pb.x-camX)*(pb.x-camX) + (pb.y-camY)*(pb.y-camY) + (pb.z-camZ)*(pb.z-camZ);
                    return da > db; // far first
                });
        }

        // Decode particle rendering mode from PSB flags
        auto particleMode = lu::assets::decode_particle_mode(psb.flags);
        bool isVelocityAligned =
            (particleMode == lu::assets::ParticleMode::VelocityStreak ||
             particleMode == lu::assets::ParticleMode::VelocityStreakNoDrag);

        for (size_t pi : particleOrder) {
            const auto& p = em.sim.particles[pi];
            float t = p.maxLife > 0.0f ? p.shownAge / p.maxLife : 0.0f;
            auto c = psb_lerp_color(info, t);
            float sz = psb_lerp_size(p, info, t);
            const float hw = sz * info.scale[0], hh = sz * info.scale[1];

            // A track key has its own texture list; the file's is the edited view.
            const bool tracked = em.sim.trackInfo.has_value();
            const int frames = static_cast<int>(tracked ? info.assets.size() : psb.texture_uv_rects.size());
            const int texIdx = psb_texture_index(info, p, frames);
            float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
            if (em.hasTexture && texIdx < frames) {
                if (tracked) {
                    const auto& uv = info.assets[texIdx].uv;
                    u0 = uv[0]; v0 = uv[1]; u1 = uv[2]; v1 = uv[3];
                } else {
                    const auto& uv = psb.texture_uv_rects[texIdx];
                    u0 = uv.u_min; v0 = uv.v_min; u1 = uv.u_max; v1 = uv.v_max;
                }
            }

            glColor4f(c.r, c.g, c.b, c.a);

            if (isVelocityAligned) {
                // Velocity-aligned streak: quad stretches along velocity direction
                // The particle becomes a streak/spark oriented by its velocity
                float speed = std::sqrt(p.vx*p.vx + p.vy*p.vy + p.vz*p.vz);
                if (speed < 0.001f) {
                    // No velocity — fall back to billboard
                    glPushMatrix();
                    glTranslatef(p.x, p.y, p.z);
                    glRotatef(orbitYaw_, 0, 1, 0);
                    glRotatef(orbitPitch_, 1, 0, 0);
                    glBegin(GL_QUADS);
                    if (em.hasTexture) {
                        glTexCoord2f(u0,v1); glVertex3f(-hw,-hh,0);
                        glTexCoord2f(u1,v1); glVertex3f( hw,-hh,0);
                        glTexCoord2f(u1,v0); glVertex3f( hw, hh,0);
                        glTexCoord2f(u0,v0); glVertex3f(-hw, hh,0);
                    } else {
                        glVertex3f(-hw,-hh,0); glVertex3f(hw,-hh,0);
                        glVertex3f(hw,hh,0); glVertex3f(-hw,hh,0);
                    }
                    glEnd();
                    glPopMatrix();
                } else {
                    // Build streak quad aligned to velocity, perpendicular to camera
                    float dirX = p.vx / speed, dirY = p.vy / speed, dirZ = p.vz / speed;

                    // Camera direction (view vector)
                    float cyR = orbitYaw_ * DEG_TO_RAD, cpR = orbitPitch_ * DEG_TO_RAD;
                    float viewX = std::sin(cyR) * std::cos(cpR);
                    float viewY = std::sin(cpR);
                    float viewZ = std::cos(cyR) * std::cos(cpR);

                    // Cross product: right = velocity × view (perpendicular to both)
                    float rx = dirY * viewZ - dirZ * viewY;
                    float ry = dirZ * viewX - dirX * viewZ;
                    float rz = dirX * viewY - dirY * viewX;
                    float rLen = std::sqrt(rx*rx + ry*ry + rz*rz);
                    if (rLen > 0.001f) { rx /= rLen; ry /= rLen; rz /= rLen; }

                    // Streak length proportional to speed, width = sz
                    float halfW = hw * 0.5f;
                    float halfL = hh + speed * 0.05f; // stretch by velocity

                    // 4 corners: along velocity ± halfL, perpendicular ± halfW
                    float x0 = p.x - dirX * halfL - rx * halfW;
                    float y0 = p.y - dirY * halfL - ry * halfW;
                    float z0 = p.z - dirZ * halfL - rz * halfW;
                    float x1 = p.x + dirX * halfL - rx * halfW;
                    float y1 = p.y + dirY * halfL - ry * halfW;
                    float z1 = p.z + dirZ * halfL - rz * halfW;
                    float x2 = p.x + dirX * halfL + rx * halfW;
                    float y2 = p.y + dirY * halfL + ry * halfW;
                    float z2 = p.z + dirZ * halfL + rz * halfW;
                    float x3 = p.x - dirX * halfL + rx * halfW;
                    float y3 = p.y - dirY * halfL + ry * halfW;
                    float z3 = p.z - dirZ * halfL + rz * halfW;

                    glBegin(GL_QUADS);
                    if (em.hasTexture) {
                        glTexCoord2f(u0,v1); glVertex3f(x0,y0,z0);
                        glTexCoord2f(u1,v1); glVertex3f(x1,y1,z1);
                        glTexCoord2f(u1,v0); glVertex3f(x2,y2,z2);
                        glTexCoord2f(u0,v0); glVertex3f(x3,y3,z3);
                    } else {
                        glVertex3f(x0,y0,z0); glVertex3f(x1,y1,z1);
                        glVertex3f(x2,y2,z2); glVertex3f(x3,y3,z3);
                    }
                    glEnd();
                }
            } else {
                // Billboard modes (0, 1, 3, 4, and model fallback 6-9)
                glPushMatrix();
                glTranslatef(p.x, p.y, p.z);

                // The effect's FACING only chooses whether the .psb's own facing
                // flags apply (>= 0) or not; it is not a mode. Camera-facing here.
                glRotatef(orbitYaw_, 0, 1, 0);
                glRotatef(orbitPitch_, 1, 0, 0);
                glRotatef((p.rotation + emitterRotation) / DEG_TO_RAD, 0, 0, 1);

                glBegin(GL_QUADS);
                if (em.hasTexture) {
                    glTexCoord2f(u0,v1); glVertex3f(-hw,-hh,0);
                    glTexCoord2f(u1,v1); glVertex3f( hw,-hh,0);
                    glTexCoord2f(u1,v0); glVertex3f( hw, hh,0);
                    glTexCoord2f(u0,v0); glVertex3f(-hw, hh,0);
                } else {
                    glVertex3f(-hw,-hh,0); glVertex3f(hw,-hh,0);
                    glVertex3f(hw,hh,0); glVertex3f(-hw,hh,0);
                }
                glEnd();
                glPopMatrix();
            }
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
    for (const auto& em : emitters_) {
        add(em.baseTransform[12], em.baseTransform[13], em.baseTransform[14], 0.0f);
        if (em.disabled) continue;
        lu::assets::PsbEmitter trial;
        lu::assets::PsbClock clock;
        std::mt19937 rng(1);
        for (int i = 0; i < 40; ++i) {
            clock.advance(0.05f);
            trial.update(em.psb, em.baseTransform, clock, rng);
            const auto& info = trial.info(em.psb);
            const float scale = std::max(std::abs(info.scale[0]), std::abs(info.scale[1]));
            for (const auto& p : trial.particles) {
                const float t = p.maxLife > 0.0f ? p.shownAge / p.maxLife : 0.0f;
                if (psb_lerp_color(info, t).a < 0.05f) continue;  // can't be seen
                add(p.x, p.y, p.z, std::abs(psb_lerp_size(p, info, t)) * scale);
            }
        }
    }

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
