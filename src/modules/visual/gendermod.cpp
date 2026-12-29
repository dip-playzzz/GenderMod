#include "gendermod.hpp"
#include "gendermod_physics.hpp"
#include "gendermod_presets.hpp"
#include "gendermod_skin.hpp"
#include "core/Diag.hpp"
#include "core/RenderState.hpp"
#include "core/SkinAccess.hpp"
#include "core/WorldRenderPass.hpp"
#include "sdk/world/NearbyActors.hpp"
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/Types.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace {

namespace diag = gendermod::diag;
using bedrocktools::memory::SignatureId;
using bedrocktools::sdk::Vec3;
using namespace gendermod;

// ---- native function types (same shapes the Hitbox module uses) ------------------------
typedef void (*Tessellator_begin_t)(void*, void*, int, int, int);
typedef void (*Tessellator_color_t)(void*, float, float, float, float);
typedef void (*Tessellator_vertex_t)(void*, float, float, float);
typedef void (*MeshHelpers_renderMeshImmediately_t)(void*, void*, void*, char*);
typedef bool (*Actor_isPlayer_t)(void*);
typedef bool (*Actor_isInvisible_t)(void*);

// Primitive modes understood by the tessellator: 1 = quad list, 2 = triangle list.
// The menu's "Debug Primitive" setting switches between them at runtime.
constexpr int kPrimitiveQuads = 1;
constexpr int kPrimitiveTriangles = 2;
constexpr int kMobActorType = 0x100;

Tessellator_begin_t s_tessBegin = nullptr;
Tessellator_color_t s_tessColor = nullptr;
Tessellator_vertex_t s_tessVertex = nullptr;
MeshHelpers_renderMeshImmediately_t s_renderMesh = nullptr;
Actor_isPlayer_t s_isPlayer = nullptr;
Actor_isInvisible_t s_isInvisible = nullptr;

GenderModModule* g_mod = nullptr;
void* g_localPlayer = nullptr;
std::uint32_t g_colorArgb = 0xFFE8B88A;
std::atomic<bool> g_diag{false};

// ---- per-actor animation + skin state ---------------------------------------------------
struct ActorState {
    Vec3 prev{}, cur{}, renderPos{};
    double stamp = 0.0;
    double lastTime = 0.0;
    std::uint64_t lastFrame = 0;
    bool init = false;

    Vec3 smoothVel{};
    Vec3 lowAccel{};
    float bodyYaw = 0.0f;

    Spring3 left{}, right{};

    skin::Patch patch[2];     // 0 = player's left, 1 = player's right
    bool skinOk = false;
    int sampledDetail = -1;
    double nextSample = 0.0;
};

std::unordered_map<void*, ActorState> s_states;
std::uint64_t s_frame = 0;
int s_skinLogs = 0;

// ---- diagnostics statistics (only collected while the Diagnostics toggle is on) -----------
struct Stats {
    double windowStart = 0.0;
    unsigned frames = 0, drawn = 0, actors = 0, parts = 0, verts = 0;
    unsigned skipNoLocal = 0, skipFirstPerson = 0, skipAabb = 0, skipNoFns = 0;
    unsigned skinOk = 0, skinFail = 0;
    double msSum = 0.0, msMax = 0.0;
    bool lastThirdPerson = false;
};
Stats s_stats;

double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

float lerpf(float a, float b, float t) { return a + (b - a) * t; }

bool readAABB(void* actor, bedrocktools::sdk::AABB& out) {
    if (!actor) return false;
    namespace off = bedrocktools::sdk::offsets;
    auto base = reinterpret_cast<std::uintptr_t>(actor);
    auto builtIn = *reinterpret_cast<std::uintptr_t*>(base + off::Actor::mStateVectorComponent);
    if (!builtIn) return false;
    auto comp = *reinterpret_cast<std::uintptr_t*>(base + off::Actor::mStateVectorComponent +
                                                  off::BuiltInActorComponents::mAABBShapeComponent);
    if (!comp) return false;
    auto v = *reinterpret_cast<bedrocktools::sdk::AABB*>(comp + off::AABBShapeComponent::mAABB);
    if (!std::isfinite(v.min.x) || !std::isfinite(v.min.y) || !std::isfinite(v.min.z) ||
        !std::isfinite(v.max.x) || !std::isfinite(v.max.y) || !std::isfinite(v.max.z)) return false;
    if (v.max.x <= v.min.x || v.max.y <= v.min.y || v.max.z <= v.min.z) return false;
    out = v;
    return true;
}

float readHeadYaw(void* actor) {
    namespace off = bedrocktools::sdk::offsets;
    auto base = reinterpret_cast<std::uintptr_t>(actor);
    auto comp = *reinterpret_cast<std::uintptr_t*>(base + off::Actor::mActorRotationComponent);
    if (!comp) return 0.0f;
    return reinterpret_cast<bedrocktools::sdk::Vec2*>(comp)->y;   // x = pitch, y = yaw
}

// ---- shape + physics resolved from the active preset ---------------------------------------
struct Shape {
    float hw, hh, hd;
    float spacing;
    int heightPercent;
    float physicsScale;
    int layerCount;
    Layer layers[2];
};

Shape resolveShape(const GenderModModule& m) {
    const Preset& p = kPresets[std::clamp(m.preset, 0, static_cast<int>(PresetCount) - 1)];
    Shape s{p.halfWidth, p.halfHeight, p.halfDepth, p.spacing, p.heightPercent, p.physicsScale,
            p.layerCount, {p.layers[0], p.layers[1]}};
    if (m.preset == Custom) {
        s.hw *= m.widthScale;
        s.hh *= m.heightScale;
        s.hd *= m.depthScale;
        s.spacing = static_cast<float>(m.spacing) / 100.0f;
        s.heightPercent = m.heightPercent;
    }
    s.hw *= m.sizeScale;
    s.hh *= m.sizeScale;
    s.hd *= m.sizeScale;
    return s;
}

PhysicsParams makeParams(const GenderModModule& m, const Shape& shape) {
    PhysicsParams p;
    p.stiffness = 40.0f + m.physicsSpringStrength * 260.0f;
    p.damping = 3.0f + m.physicsDampingStrength * 17.0f;
    p.bounce = m.physicsBounceStrength * 2.0f * shape.physicsScale;
    p.sway = m.physicsSwayStrength * 2.0f;
    p.maxOffset = 0.07f;
    return p;
}

int detailCells(int detail) { return detail <= 0 ? 1 : (detail == 1 ? 2 : 4); }

// Advances one actor's animation by one frame.
void updateState(ActorState& st, const Vec3& target, float headYaw, double now, const GenderModModule& m,
                 const Shape& shape) {
    float dt = static_cast<float>(now - st.lastTime);
    bool stale = !st.init || dt > 0.25f || dt <= 0.0f;

    if (stale) {
        st = ActorState{};
        st.init = true;
        st.prev = st.cur = st.renderPos = target;
        st.stamp = now;
        st.bodyYaw = headYaw;
        st.lastTime = now;
        st.lastFrame = s_frame;
        return;
    }

    // Positions only change on game ticks (20 Hz). Interpolate between them so the parts
    // move as smoothly as the player model does.
    float dx = target.x - st.cur.x, dy = target.y - st.cur.y, dz = target.z - st.cur.z;
    float moved2 = dx * dx + dy * dy + dz * dz;
    if (moved2 > 1e-8f) {
        if (moved2 > 64.0f) {                 // teleport: snap
            st.prev = st.cur = st.renderPos = target;
        } else {
            st.prev = st.renderPos;
            st.cur = target;
        }
        st.stamp = now;
    }
    float alpha = std::clamp(static_cast<float>((now - st.stamp) / 0.05), 0.0f, 1.0f);
    Vec3 newPos{lerpf(st.prev.x, st.cur.x, alpha), lerpf(st.prev.y, st.cur.y, alpha),
                lerpf(st.prev.z, st.cur.z, alpha)};

    // Velocity -> acceleration, low-passed, with the slow component (gravity, constant speed)
    // removed so only real changes make the parts move.
    Vec3 rawVel{(newPos.x - st.renderPos.x) / dt, (newPos.y - st.renderPos.y) / dt,
                (newPos.z - st.renderPos.z) / dt};
    st.renderPos = newPos;

    float kVel = 1.0f - std::exp(-dt * 12.0f);
    Vec3 prevVel = st.smoothVel;
    st.smoothVel.x += (rawVel.x - st.smoothVel.x) * kVel;
    st.smoothVel.y += (rawVel.y - st.smoothVel.y) * kVel;
    st.smoothVel.z += (rawVel.z - st.smoothVel.z) * kVel;

    Vec3 accel{(st.smoothVel.x - prevVel.x) / dt, (st.smoothVel.y - prevVel.y) / dt,
               (st.smoothVel.z - prevVel.z) / dt};
    float kLow = 1.0f - std::exp(-dt * 4.0f);
    st.lowAccel.x += (accel.x - st.lowAccel.x) * kLow;
    st.lowAccel.y += (accel.y - st.lowAccel.y) * kLow;
    st.lowAccel.z += (accel.z - st.lowAccel.z) * kLow;

    float hSpeed = std::sqrt(st.smoothVel.x * st.smoothVel.x + st.smoothVel.z * st.smoothVel.z);
    st.bodyYaw = updateBodyYaw(st.bodyYaw, headYaw, hSpeed > 0.1f, dt);

    if (m.physics) {
        LocalAccel a = toLocal(accel.x - st.lowAccel.x, accel.y - st.lowAccel.y,
                               accel.z - st.lowAccel.z, st.bodyYaw);
        a.right = std::clamp(a.right, -60.0f, 60.0f);
        a.up = std::clamp(a.up, -60.0f, 60.0f);
        a.fwd = std::clamp(a.fwd, -60.0f, 60.0f);

        PhysicsParams p = makeParams(m, shape);
        PhysicsParams pl = p, pr = p;
        pl.stiffness *= 0.97f;      // tiny difference so the two don't move in lockstep
        pr.stiffness *= 1.03f;
        stepSpring3(st.left, a, dt, pl);
        stepSpring3(st.right, a, dt, pr);
    } else {
        resetSpring3(st.left);
        resetSpring3(st.right);
    }

    st.lastTime = now;
    st.lastFrame = s_frame;
}

// Reads the skin and samples both chest patches. Re-runs every few seconds and when the
// detail setting changes, so skin changes show up without restarting.
void refreshSkin(ActorState& st, void* actor, double now, int detail, bool isLocal) {
    if (detail == st.sampledDetail && now < st.nextSample) return;
    st.sampledDetail = detail;
    st.nextSample = now + 3.0;

    const int n = detailCells(detail);
    const auto image = bedrocktools::core::skin::fromPlayer(actor);
    const char* reason = nullptr;
    st.skinOk = false;
    if (!image) {
        reason = "no readable skin image";
    } else if (skin::samplePatch(image.pixels, image.width, image.height, 0, n, st.patch[0]) &&
               skin::samplePatch(image.pixels, image.width, image.height, 1, n, st.patch[1])) {
        st.skinOk = true;
    } else if (image.width % 64 != 0 || image.width < 64) {
        reason = "unsupported skin size";
    } else {
        reason = "chest area is fully transparent";
    }

    if (s_stats.windowStart > 0.0) (st.skinOk ? s_stats.skinOk : s_stats.skinFail)++;
    if (s_skinLogs < 8) {
        ++s_skinLogs;
        if (st.skinOk) {
            diag::log("skin sample (%s): %ux%u ok, %dx%d cells, left avg %08X, right avg %08X", isLocal ? "you" : "other player",
                      image.width, image.height, n, n, st.patch[0].average, st.patch[1].average);
        } else {
            diag::log("skin sample (%s): FAILED (%s)%s, using the fallback color", isLocal ? "you" : "other player", reason,
                      image ? "" : " - skin pointer/offsets may not match this game version");
            if (image) diag::log("  skin image is %ux%u", image.width, image.height);
        }
    }
}

// ---- geometry ----------------------------------------------------------------------------
struct Part {
    Vec3 center;       // camera-relative
    Vec3 r, u, f;      // unit axes
    float hw, hh, hd;  // half extents
    std::uint32_t color;                          // solid color (ARGB)
    int cellsPerSide;                             // 0 = no per-cell front face
    std::array<std::uint32_t, skin::kMaxCells * skin::kMaxCells> cells;
};

constexpr int kFaces[6][4] = {{1, 3, 7, 5}, {0, 4, 6, 2}, {2, 6, 7, 3},
                              {0, 1, 5, 4}, {4, 5, 7, 6}, {0, 2, 3, 1}};
constexpr float kShade[6] = {0.85f, 0.85f, 1.00f, 0.60f, 0.90f, 0.75f};
constexpr int kFrontFace = 4;   // +forward

float g_brightness = 1.0f;   // final color multiplier for this frame
float g_ambient = 1.0f;      // smoothed sky brightness estimate, 0.25 (night) .. 1 (day)

inline void setColor(void* tess, std::uint32_t argb, float shade, float opacity) {
    const float k = shade * g_brightness;
    s_tessColor(tess, ((argb >> 16) & 0xFF) / 255.0f * k, ((argb >> 8) & 0xFF) / 255.0f * k,
                (argb & 0xFF) / 255.0f * k, ((argb >> 24) & 0xFF) / 255.0f * opacity);
}

int g_primitive = kPrimitiveTriangles;

// Vertices one quad takes, drawn double-sided (both windings) so it renders whether or not
// the material culls back faces.
inline int verticesPerQuad() { return g_primitive == kPrimitiveQuads ? 8 : 12; }

inline void emitQuad(void* tess, const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d) {
    const Vec3* q[4] = {&a, &b, &c, &d};
    if (g_primitive == kPrimitiveQuads) {
        static constexpr int order[8] = {0, 1, 2, 3, 3, 2, 1, 0};
        for (int t = 0; t < 8; ++t) s_tessVertex(tess, q[order[t]]->x, q[order[t]]->y, q[order[t]]->z);
        return;
    }
    static constexpr int tri[12] = {0, 1, 2, 0, 2, 3, 0, 2, 1, 0, 3, 2};
    for (int t = 0; t < 12; ++t) s_tessVertex(tess, q[tri[t]]->x, q[tri[t]]->y, q[tri[t]]->z);
}

int vertexCount(const Part& p) {
    return verticesPerQuad() * ((p.cellsPerSide > 0 ? p.cellsPerSide * p.cellsPerSide : 1) + 5);
}

void emitPart(void* tess, const Part& p, float opacity) {
    auto at = [&](float x, float y, float z) {
        return Vec3{p.center.x + p.r.x * x + p.u.x * y + p.f.x * z,
                    p.center.y + p.r.y * x + p.u.y * y + p.f.y * z,
                    p.center.z + p.r.z * x + p.u.z * y + p.f.z * z};
    };
    Vec3 c[8];
    for (int i = 0; i < 8; ++i) c[i] = at((i & 1) ? p.hw : -p.hw, (i & 2) ? p.hh : -p.hh, (i & 4) ? p.hd : -p.hd);

    for (int f = 0; f < 6; ++f) {
        if (f == kFrontFace && p.cellsPerSide > 0) {
            // Seen from the front, the player's right is on the viewer's left, so texture
            // columns run along -right and rows run downward.
            const int n = p.cellsPerSide;
            const float cw = 2.0f * p.hw / n, ch = 2.0f * p.hh / n;
            for (int j = 0; j < n; ++j) {
                for (int i = 0; i < n; ++i) {
                    const float x0 = p.hw - i * cw, x1 = p.hw - (i + 1) * cw;
                    const float y0 = p.hh - j * ch, y1 = p.hh - (j + 1) * ch;
                    setColor(tess, p.cells[static_cast<std::size_t>(j * n + i)], kShade[f], opacity);
                    emitQuad(tess, at(x0, y0, p.hd), at(x1, y0, p.hd), at(x1, y1, p.hd), at(x0, y1, p.hd));
                }
            }
            continue;
        }
        setColor(tess, p.color, kShade[f], opacity);
        const int* q = kFaces[f];
        emitQuad(tess, c[q[0]], c[q[1]], c[q[2]], c[q[3]]);
    }
}

// Builds the parts for one player and appends them to `out`.
void collectParts(void* actor, bool isLocal, double now, const Vec3& cam, std::vector<Part>& out) {
    bedrocktools::sdk::AABB aabb;
    if (!readAABB(actor, aabb)) { if (g_diag.load(std::memory_order_relaxed)) ++s_stats.skipAabb; return; }

    const GenderModModule& m = *g_mod;
    const Shape shape = resolveShape(m);

    Vec3 target{(aabb.min.x + aabb.max.x) * 0.5f, aabb.min.y, (aabb.min.z + aabb.max.z) * 0.5f};
    ActorState& st = s_states[actor];
    updateState(st, target, readHeadYaw(actor), now, m, shape);
    if (m.useSkinColors) refreshSkin(st, actor, now, m.skinDetail, isLocal);
    if (g_diag.load(std::memory_order_relaxed)) ++s_stats.actors;

    constexpr float kDeg = 3.14159265f / 180.0f;
    const float yaw = st.bodyYaw * kDeg;
    const Vec3 f{-std::sin(yaw), 0.0f, std::cos(yaw)};
    const Vec3 r{-f.z, 0.0f, f.x};
    const Vec3 u{0.0f, 1.0f, 0.0f};

    const float height = aabb.max.y - aabb.min.y;
    const float chestY = st.renderPos.y + height * (static_cast<float>(shape.heightPercent) / 100.0f);
    const float half = shape.spacing * 0.5f;
    const float baseFwd = 0.125f + shape.hd - 0.02f;     // slightly embedded in the torso

    const bool useSkin = m.useSkinColors && st.skinOk && !m.debugBright;
    const int n = useSkin ? detailCells(m.skinDetail) : 0;

    for (int side = 0; side < 2; ++side) {
        const Spring3& sp = side == 0 ? st.left : st.right;
        const float offR = (side == 0 ? -half : half) + sp.right.pos;
        const float offF = sp.fwd.pos;
        const float offU = sp.up.pos;
        const skin::Patch& patch = st.patch[side];

        for (int layerIndex = 0; layerIndex < shape.layerCount; ++layerIndex) {
            const Layer& layer = shape.layers[layerIndex];
            Part part{};
            part.hw = shape.hw * layer.width;
            part.hh = shape.hh * layer.height;
            part.hd = shape.hd * layer.depth;
            float forward = baseFwd + offF;
            if (layer.attachFront) forward += shape.hd + part.hd - 0.01f;
            part.center = {st.renderPos.x + r.x * offR + f.x * forward - cam.x,
                           chestY + offU - cam.y,
                           st.renderPos.z + r.z * offR + f.z * forward - cam.z};
            part.r = r; part.u = u; part.f = f;
            if (useSkin) {
                part.color = patch.average;
                if (layerIndex == 0) {            // the base box shows the real skin pixels
                    part.cellsPerSide = n;
                    part.cells = patch.cell;
                }
            } else {
                part.color = m.debugBright ? 0xFFFF00FFu : g_colorArgb;
            }
            out.push_back(part);
        }
    }
}

void flushStats(double now) {
    if (s_stats.windowStart == 0.0) { s_stats.windowStart = now; return; }
    if (now - s_stats.windowStart < 1.0) return;
    const Stats& s = s_stats;
    diag::log("stats: frames=%u drawn=%u actors=%u parts=%u verts=%u thirdPerson=%d | skipped noLocal=%u firstPerson=%u "
              "aabb=%u noFns=%u | skin ok=%u fail=%u | render cost avg=%.3fms max=%.3fms | primitive=%s bright=%d ambient=%.2f brightness=%.2f",
              s.frames, s.drawn, s.actors, s.parts, s.verts, s.lastThirdPerson ? 1 : 0, s.skipNoLocal, s.skipFirstPerson,
              s.skipAabb, s.skipNoFns, s.skinOk, s.skinFail, s.drawn ? s.msSum / s.drawn : 0.0, s.msMax,
              g_primitive == kPrimitiveQuads ? "quads" : "triangles", g_mod && g_mod->debugBright ? 1 : 0, g_ambient, g_brightness);
    s_stats = Stats{};
    s_stats.windowStart = now;
}

void renderCallback(void* levelRenderer, void* screenContext) {
    const bool stats = g_diag.load(std::memory_order_relaxed);
    const double start = nowSeconds();
    if (stats) ++s_stats.frames;

    if (!g_mod || !g_mod->enabled) return;
    if (!g_localPlayer) { if (stats) ++s_stats.skipNoLocal; return; }
    if (!s_tessBegin || !s_tessColor || !s_tessVertex || !s_renderMesh) { if (stats) ++s_stats.skipNoFns; return; }
    if (!screenContext || reinterpret_cast<std::uintptr_t>(screenContext) < 0x1000) return;

    namespace off = bedrocktools::sdk::offsets;
    auto tessPtr = *reinterpret_cast<std::uintptr_t*>(reinterpret_cast<std::uintptr_t>(screenContext) +
                                                      off::ScreenContext::mTessellator);
    if (tessPtr < 0x1000) { diag::logOnce("no-tess", "render: tessellator pointer is null, nothing can be drawn"); return; }
    void* tess = reinterpret_cast<void*>(tessPtr);

    auto lrp = *reinterpret_cast<std::uintptr_t*>(reinterpret_cast<std::uintptr_t>(levelRenderer) +
                                                  off::LevelRenderer::mLevelRendererPlayer);
    if (lrp < 0x1000) { diag::logOnce("no-lrp", "render: LevelRendererPlayer pointer is null, nothing can be drawn"); return; }
    const Vec3 cam = *reinterpret_cast<Vec3*>(lrp + off::LevelRendererPlayer::mCamPos);

    // Opaque (default): the selection-box material. Translucent: the selection-overlay material,
    // which blends with whatever is behind it, so low-contrast colors become hard to see.
    void* material = nullptr;
    const char* materialName = "selection box (opaque)";
    if (g_mod->material == 1) {
        material = reinterpret_cast<void*>(lrp + off::LevelRendererPlayer::mSelectionOverlayMaterial);
        materialName = "selection overlay (translucent)";
        if (!bedrocktools::sdk::field<void*>(material, 0)) material = nullptr;
    }
    if (!material) {
        material = bedrocktools::core::selectionBoxMaterial(reinterpret_cast<void*>(lrp));
        if (g_mod->material == 1) materialName = "selection box (overlay unavailable)";
    }
    g_primitive = g_mod->debugPrimitive == 1 ? kPrimitiveQuads : kPrimitiveTriangles;

    // Estimate how bright the world is from the sky's fog color (dark at night and in storms).
    {
        const float fr = *reinterpret_cast<float*>(lrp + off::LevelRendererPlayer::mFogColorRed);
        const float fg = *reinterpret_cast<float*>(lrp + off::LevelRendererPlayer::mFogColorGreen);
        const float fb = *reinterpret_cast<float*>(lrp + off::LevelRendererPlayer::mFogColorBlue);
        float target = 1.0f;
        if (std::isfinite(fr) && std::isfinite(fg) && std::isfinite(fb) && fr >= 0 && fg >= 0 && fb >= 0 && fr <= 2 && fg <= 2 && fb <= 2) {
            const float lum = 0.2126f * fr + 0.7152f * fg + 0.0722f * fb;
            target = 0.25f + 0.75f * std::clamp(lum / 0.6f, 0.0f, 1.0f);
            diag::logOnce("fog-first", "fog color read: (%.2f %.2f %.2f) -> ambient target %.2f", fr, fg, fb, target);
        } else {
            diag::logOnce("fog-bad", "fog color unreadable (%.2f %.2f %.2f), brightness stays at 1", fr, fg, fb);
        }
        static double lastFog = 0.0;
        const float dtFog = lastFog > 0.0 ? static_cast<float>(std::min(start - lastFog, 0.25)) : 1.0f;
        lastFog = start;
        g_ambient += (target - g_ambient) * (1.0f - std::exp(-dtFog * 2.0f));
        g_brightness = g_mod->colorBrightness * (g_mod->autoBrightness ? g_ambient : 1.0f);
    }
    if (!material) { diag::logOnce("no-material", "render: no usable material (overlay and selection box both empty)"); return; }

    ++s_frame;
    std::vector<Part> parts;
    parts.reserve(16);

    // Your own character: third person only, otherwise the camera sits inside the model.
    if (g_mod->showSelf) {
        bedrocktools::sdk::AABB ab;
        if (readAABB(g_localPlayer, ab)) {
            const float ex = cam.x - (ab.min.x + ab.max.x) * 0.5f;
            const float ey = cam.y - (ab.min.y + (ab.max.y - ab.min.y) * 0.9f);
            const float ez = cam.z - (ab.min.z + ab.max.z) * 0.5f;
            const bool thirdPerson = ex * ex + ey * ey + ez * ez > 0.25f;
            s_stats.lastThirdPerson = thirdPerson;
            if (thirdPerson) collectParts(g_localPlayer, true, start, cam, parts);
            else if (stats) ++s_stats.skipFirstPerson;
        } else if (stats) {
            ++s_stats.skipAabb;
        }
    }

    if (g_mod->showOthers && s_isPlayer) {
        const bedrocktools::sdk::NearbyActors nearby{static_cast<bedrocktools::sdk::Actor*>(g_localPlayer),
                                                     {30.0f, 30.0f, 30.0f}, kMobActorType};
        for (const auto& entry : nearby.entries()) {
            void* ent = entry.actor;
            if (!ent || ent == g_localPlayer || !s_isPlayer(ent)) continue;
            if (s_isInvisible && s_isInvisible(ent)) continue;
            collectParts(ent, false, start, cam, parts);
        }
    }

    if ((s_frame % 300) == 0) {
        for (auto it = s_states.begin(); it != s_states.end();) {
            it = (s_frame - it->second.lastFrame > 120) ? s_states.erase(it) : std::next(it);
        }
    }

    if (!parts.empty()) {
        bedrocktools::core::ScopedShaderColor shaderColor(screenContext);
        if (!shaderColor) { diag::logOnce("no-shader-color", "render: shader color holder is null, skipping draw"); return; }

        int verts = 0;
        for (const Part& p : parts) verts += vertexCount(p);

        diag::logOnce("render-begin", "first draw: %zu part(s), %d vertices, material=%s, cam=(%.1f %.1f %.1f). "
                      "If the log ends here the game crashed while drawing.", parts.size(), verts, materialName, cam.x, cam.y, cam.z);
        static int lastCombo = -1;
        const int combo = g_primitive * 10 + (g_mod->material == 1 ? 1 : 0) + (g_mod->debugBright ? 100 : 0);
        if (combo != lastCombo) {
            if (lastCombo != -1) diag::log("drawing with primitive=%s material=%s debugBright=%d", g_primitive == kPrimitiveQuads ? "quads" : "triangles", materialName, g_mod->debugBright);
            lastCombo = combo;
        }

        s_tessBegin(tess, nullptr, g_primitive, verts, 0);
        for (const Part& p : parts) emitPart(tess, p, g_mod->opacity);
        alignas(8) char meshData[bedrocktools::sdk::offsets::OverlayMesh::RenderMeshDataSize]{};
        s_renderMesh(screenContext, tess, material, meshData);

        diag::logOnce("render-ok", "first draw finished without crashing");
        if (stats) { ++s_stats.drawn; s_stats.parts += static_cast<unsigned>(parts.size()); s_stats.verts += static_cast<unsigned>(verts); }
    }

    if (stats) {
        const double ms = (nowSeconds() - start) * 1000.0;
        s_stats.msSum += ms;
        s_stats.msMax = std::max(s_stats.msMax, ms);
        flushStats(start);
    }
}

std::uint32_t parseColor(const std::string& s, std::uint32_t fallback) {
    if (s.size() < 2 || s[0] != '#') return fallback;
    try {
        auto v = static_cast<std::uint32_t>(std::stoul(s.substr(1), nullptr, 16));
        if (s.size() <= 7) v |= 0xFF000000u;   // "#RRGGBB" -> opaque
        return v;
    } catch (...) {
        return fallback;
    }
}

// Radio settings arrive as "2" (from the menu) or "2,Option,Option" (from the saved config).
bool parseRadio(const nlohmann::json& j, const char* key, int maxIndex, int& target) {
    if (!j.contains(key)) return false;
    try {
        const auto& value = j[key];
        int parsed;
        if (value.is_string()) parsed = std::stoi(value.get<std::string>().substr(0, value.get<std::string>().find(',')));
        else if (value.is_number_integer()) parsed = value.get<int>();
        else return false;
        target = std::clamp(parsed, 0, maxIndex);
        return true;
    } catch (...) {
        return false;
    }
}

void dumpReport(const GenderModModule& m) {
    diag::log("---- diagnostics report ----");
    diag::log("log file: %s", diag::path().c_str());
    auto sig = [](const char* label, SignatureId id) {
        const auto address = bedrocktools::memory::resolve(id);
        diag::log("  signature %-36s %s", label, address ? "found" : "MISSING");
    };
    sig("RenderLevel", SignatureId::RenderLevel);
    sig("TessellatorBegin", SignatureId::TessellatorBegin);
    sig("TessellatorColor", SignatureId::TessellatorColor);
    sig("TessellatorVertex", SignatureId::TessellatorVertex);
    sig("MeshHelpersRenderMeshImmediately2", SignatureId::MeshHelpersRenderMeshImmediately2);
    sig("ActorIsPlayer", SignatureId::ActorIsPlayer);
    sig("ActorIsInvisible", SignatureId::ActorIsInvisible);
    sig("NormalTick", SignatureId::NormalTick);
    diag::log("  local player pointer: %s", g_localPlayer ? "set" : "NOT SET (no player tick seen yet)");
    diag::log("  module enabled: %s, actors tracked: %zu", m.enabled ? "yes" : "no", s_states.size());
    diag::log("  settings: preset=%s showSelf=%d showOthers=%d skinColors=%d detail=%d physics=%d size=%.2f opacity=%.2f "
              "material=%d autoBrightness=%d brightness=%.2f",
              kPresets[std::clamp(m.preset, 0, static_cast<int>(PresetCount) - 1)].name, m.showSelf, m.showOthers,
              m.useSkinColors, m.skinDetail, m.physics, m.sizeScale, m.opacity, m.material, m.autoBrightness, m.colorBrightness);
    diag::log("---------------------------");
}

}  // namespace

// ============================================================================

GenderModModule::GenderModModule()
    : Module("Gender Mod", "Customizable skin-matched body model with bounce physics (client-side, visual only).") {
    g_mod = this;
}

GenderModModule::~GenderModModule() {
    if (g_mod == this) g_mod = nullptr;
}

void GenderModModule::onInit() {
    using bedrocktools::memory::resolve;
    auto fn = [](const char* name, SignatureId id, auto& slot) {
        const auto address = resolve(id);
        slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(address);
        diag::log("module needs %-34s %s", name, address ? "found" : "MISSING (feature unavailable)");
    };
    fn("TessellatorBegin", SignatureId::TessellatorBegin, s_tessBegin);
    fn("TessellatorColor", SignatureId::TessellatorColor, s_tessColor);
    fn("TessellatorVertex", SignatureId::TessellatorVertex, s_tessVertex);
    fn("MeshHelpersRenderMeshImmediately2", SignatureId::MeshHelpersRenderMeshImmediately2, s_renderMesh);
    fn("ActorIsPlayer", SignatureId::ActorIsPlayer, s_isPlayer);
    fn("ActorIsInvisible", SignatureId::ActorIsInvisible, s_isInvisible);
    diag::log("module needs %-34s %s", "RenderLevel", resolve(SignatureId::RenderLevel) ? "found" : "MISSING (nothing can be drawn)");

    bedrocktools::sdk::NearbyActors::initialize();
    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>([](auto& event) {
        if (g_localPlayer != event.player) diag::log("local player pointer updated: %p", static_cast<void*>(event.player));
        g_localPlayer = event.player;
    });
    diag::log("Gender Mod initialized");
}

void GenderModModule::onEnable() {
    const bool ok = bedrocktools::core::worldrender::subscribe(bedrocktools::core::worldrender::Phase::After, renderCallback);
    m_subscribed = ok;
    diag::log("Gender Mod enabled; world-render subscription: %s", ok ? "ok" : "FAILED (RenderLevel hook could not be installed)");
    dumpReport(*this);
}

void GenderModModule::onDisable() {
    s_states.clear();   // physics restarts cleanly next time
    diag::log("Gender Mod disabled");
}

void GenderModModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    auto get = [&j](const char* key, auto& field) {
        try {
            if (j.contains(key)) field = j[key].get<std::decay_t<decltype(field)>>();
        } catch (...) {}
    };
    const int oldPreset = preset;
    const bool oldDiag = diagnostics;

    get("showSelf", showSelf);
    get("showOthers", showOthers);
    parseRadio(j, "preset", static_cast<int>(PresetCount) - 1, preset);
    get("useSkinColors", useSkinColors);
    parseRadio(j, "skinDetail", 2, skinDetail);
    get("skinColor", skinColor);
    get("opacity", opacity);
    get("sizeScale", sizeScale);
    get("widthScale", widthScale);
    get("heightScale", heightScale);
    get("depthScale", depthScale);
    get("spacing", spacing);
    get("heightPercent", heightPercent);
    get("physics", physics);
    get("physicsSpringStrength", physicsSpringStrength);
    get("physicsDampingStrength", physicsDampingStrength);
    get("physicsBounceStrength", physicsBounceStrength);
    get("physicsSwayStrength", physicsSwayStrength);
    get("diagnostics", diagnostics);
    get("debugBright", debugBright);
    parseRadio(j, "debugPrimitive", 1, debugPrimitive);
    parseRadio(j, "material", 1, material);
    get("autoBrightness", autoBrightness);
    get("colorBrightness", colorBrightness);

    opacity = std::clamp(opacity, 0.05f, 1.0f);
    colorBrightness = std::clamp(colorBrightness, 0.0f, 1.0f);
    sizeScale = std::clamp(sizeScale, 0.1f, 5.0f);
    widthScale = std::clamp(widthScale, 0.1f, 5.0f);
    heightScale = std::clamp(heightScale, 0.1f, 5.0f);
    depthScale = std::clamp(depthScale, 0.1f, 5.0f);
    spacing = std::clamp(spacing, 0, 200);
    heightPercent = std::clamp(heightPercent, 0, 200);
    g_colorArgb = parseColor(skinColor, g_colorArgb);

    g_diag.store(diagnostics, std::memory_order_relaxed);
    diag::setVerbose(diagnostics);
    if (diagnostics && !oldDiag) {
        diag::log("diagnostics turned on: per-second render statistics will be written to the log");
        dumpReport(*this);
    } else if (!diagnostics && oldDiag) {
        diag::log("diagnostics turned off");
    }
    if (preset != oldPreset) {
        diag::log("preset changed to %s%s", kPresets[std::clamp(preset, 0, static_cast<int>(PresetCount) - 1)].name,
                  preset == Custom ? " (width/height/depth/spacing/height settings now apply)"
                                   : " (width/height/depth/spacing/height settings are ignored; Size and Physics still apply)");
    }
}

void GenderModModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["showSelf"] = showSelf;
    j["showOthers"] = showOthers;
    j["preset"] = std::to_string(preset) + ",Female,Male,Subtle,Custom";
    j["useSkinColors"] = useSkinColors;
    j["skinDetail"] = std::to_string(skinDetail) + ",Low,Medium,High";
    j["skinColor"] = skinColor;
    j["opacity"] = opacity;
    j["sizeScale"] = sizeScale;
    j["widthScale"] = widthScale;
    j["heightScale"] = heightScale;
    j["depthScale"] = depthScale;
    j["spacing"] = spacing;
    j["heightPercent"] = heightPercent;
    j["physics"] = physics;
    j["physicsSpringStrength"] = physicsSpringStrength;
    j["physicsDampingStrength"] = physicsDampingStrength;
    j["physicsBounceStrength"] = physicsBounceStrength;
    j["physicsSwayStrength"] = physicsSwayStrength;
    j["diagnostics"] = diagnostics;
    j["debugBright"] = debugBright;
    j["debugPrimitive"] = std::to_string(debugPrimitive) + ",Triangles,Quads";
    j["material"] = std::to_string(material) + ",Opaque,Translucent";
    j["autoBrightness"] = autoBrightness;
    j["colorBrightness"] = colorBrightness;
}
