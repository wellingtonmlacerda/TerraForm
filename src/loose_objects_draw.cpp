#include "loose_objects.h"

#include "anim/skeleton.h"
#include "raymath.h"

#include <algorithm>
#include <cstring>
#include <map>

// Desenho por codigo dos objetos soltos. Para trocar por modelo, so' este arquivo muda.
namespace loose {
namespace {

struct Paint { float r, g, b; };

// Faces da pedra: o casco convexo dos mesmos pontos que colidem.
struct Hull { std::vector<int> triangles; };
const Hull& hull_of(uint32_t look) {
    static std::map<const std::vector<Vec3>*, Hull> made;           // cinco formas; nao depende da partida
    const std::vector<Vec3>& points = rock_points(look);
    Hull& hull = made[&points];
    if (!hull.triangles.empty()) return hull;
    const int n = (int)points.size();
    for (int a = 0; a < n; ++a)
        for (int b = 0; b < n; ++b)
            for (int c = 0; c < n; ++c) {
                if (a == b || b == c || a == c || a > b || a > c) continue;     // cada face uma vez, comecando no menor indice
                const Vec3 normal = vec3_cross(vec3_sub(points[(size_t)b], points[(size_t)a]), vec3_sub(points[(size_t)c], points[(size_t)a]));
                const bool outside = std::all_of(points.begin(), points.end(), [&](const Vec3& p) { return vec3_dot(normal, vec3_sub(p, points[(size_t)a])) < 1e-5f; });
                if (outside) hull.triangles.insert(hull.triangles.end(), {a, b, c});
            }
    return hull;
}

void corner(const physics::Pose& at, const Vec3& p) {
    const Vec3 w = physics::to_world(at, p);
    rlVertex3f(w.x, w.y, w.z);
}
void normal(const physics::Pose& at, const Vec3& n) {
    const Vec3 w = physics::rotate(at.rotation, vec3_normalize(n));
    rlNormal3f(w.x, w.y, w.z);
}

void draw_rock(const physics::Pose& at, const Object& o) {
    const std::vector<Vec3>& points = rock_points(o.look);
    const float shade = 0.85f + 0.25f*(float)((o.look >> 12) & 15u)/15.0f;
    rlColor4f(0.40f*shade, 0.27f*shade, 0.20f*shade, 1.0f);
    const auto scaled = [&](int i) { const Vec3& p = points[(size_t)i]; return Vec3{p.x*o.half.x, p.y*o.half.y, p.z*o.half.z}; };
    const std::vector<int>& faces = hull_of(o.look).triangles;
    for (size_t i = 0; i + 2 < faces.size(); i += 3) {
        const Vec3 a = scaled(faces[i]), b = scaled(faces[i + 1]), c = scaled(faces[i + 2]);
        normal(at, vec3_cross(vec3_sub(b, a), vec3_sub(c, a)));
        corner(at, a);
        corner(at, b);
        corner(at, c);
        corner(at, c);
    }
}

void draw_box(const physics::Pose& at, const Vec3& center, const Vec3& h, Paint paint) {
    rlColor4f(paint.r, paint.g, paint.b, 1.0f);
    for (int axis = 0; axis < 3; ++axis) {
        for (const float side : {1.0f, -1.0f}) {
            const Vec3 n = axis == 0 ? Vec3{side, 0, 0} : axis == 1 ? Vec3{0, side, 0} : Vec3{0, 0, side};
            const Vec3 u = axis == 0 ? Vec3{0, h.y, 0} : Vec3{h.x, 0, 0}, v = axis == 2 ? Vec3{0, h.y, 0} : Vec3{0, 0, h.z};
            const Vec3 middle = vec3_add(center, {n.x*h.x, n.y*h.y, n.z*h.z});
            normal(at, n);
            corner(at, vec3_add(middle, vec3_add(u, v)));
            corner(at, vec3_add(middle, vec3_sub(u, v)));
            corner(at, vec3_sub(middle, vec3_add(u, v)));
            corner(at, vec3_sub(middle, vec3_sub(u, v)));
        }
    }
}

void draw_crate(const physics::Pose& at, const Object& o) {
    constexpr Paint kBodies[] = {{0.62f, 0.60f, 0.55f}, {0.30f, 0.34f, 0.33f}, {0.70f, 0.36f, 0.13f}};
    const Paint body = kBodies[(o.look >> 9) % 3u];
    constexpr Paint kTrim{0.15f, 0.16f, 0.18f};
    const Vec3 h = o.half;
    draw_box(at, {}, {0.94f*h.x, 0.94f*h.y, 0.94f*h.z}, body);
    for (const float s : {1.0f, -1.0f}) {
        draw_box(at, {s*0.62f*h.x, 0, 0}, {0.07f*h.x, h.y, h.z}, kTrim);
        draw_box(at, {0, s*0.90f*h.y, 0}, {h.x, 0.10f*h.y, h.z}, kTrim);
    }
    draw_box(at, {0, 0.30f*h.y, 0}, {0.20f*h.x, 0.18f*h.y, 0.965f*h.z}, {0.80f, 0.78f, 0.72f});
}

void draw_debris(const physics::Pose& at, const Object& o) {
    const Vec3 h = o.half;
    const bool burnt = (o.look >> 7) % 2u == 0;
    draw_box(at, {}, {h.x, 0.45f*h.y, h.z}, burnt ? Paint{0.22f, 0.19f, 0.17f} : Paint{0.64f, 0.63f, 0.60f});
    for (const float s : {0.7f, -0.05f, -0.75f}) draw_box(at, {s*h.x, 0.1f*h.y, 0}, {0.05f*h.x, 0.9f*h.y, 0.92f*h.z}, {0.36f, 0.37f, 0.39f});
    draw_box(at, {0, 0.1f*h.y, 0.72f*h.z}, {0.9f*h.x, 0.8f*h.y, 0.06f*h.z}, {0.30f, 0.30f, 0.32f});
}

void draw_all() {
    rlSetTexture(rlGetTextureIdDefault());
    rlBegin(RL_QUADS);
    for (const Object& o : objects()) {
        const physics::Pose at = physics::render_pose(o.body);
        if (!gfx::visible({at.position.x, at.position.y, at.position.z}, vec3_length(o.half))) continue;
        switch (o.kind) {
            case Kind::Rock:   draw_rock(at, o); break;
            case Kind::Crate:  draw_crate(at, o); break;
            case Kind::Debris: draw_debris(at, o); break;
        }
    }
    rlEnd();
}

// Muda quando um objeto nasce, some, rola ou gira. Quase sempre todos dormem, e a sombra gravada continua valendo.
uint64_t arrangement() {
    uint64_t sum = 0xCBF29CE484222325ull;
    for (const Object& o : objects()) {
        const physics::Pose at = physics::render_pose(o.body);
        const float values[] = {at.position.x, at.position.y, at.position.z, at.rotation.x, at.rotation.y, at.rotation.z, at.rotation.w,
                                o.half.x, o.half.y, o.half.z};
        for (const float value : values) {
            uint32_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            sum = (sum ^ bits)*0x100000001B3ull;
        }
        sum = (sum ^ (((uint64_t)o.look << 8) | (uint64_t)o.kind))*0x100000001B3ull;
    }
    return sum;
}

gfx::ShadowCache s_shadow;

}  // namespace

void draw(gfx::Pass pass) {
    if (pass == gfx::Pass::Transparent || objects().empty()) return;
    if (pass == gfx::Pass::Shadow) s_shadow.draw(arrangement(), draw_all);
    else draw_all();
}

}  // namespace loose
