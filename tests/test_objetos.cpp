// Modelos dos objetos de engenharia (tools/props). Confere no arquivo o que o jogo vai supor: tamanho igual ao
// da colisao, partes moveis, encaixes, orcamento de triangulos e malha sem defeito.

#include "test_framework.h"

#include "base_exterior.h"
#include "gfx/model.h"
#include "player_gear.h"
#include "prop_models.h"

#include "raymath.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {

const gfx::ModelData& model_of(const std::string& name) {
    static std::map<std::string, gfx::ModelData> cache;
    const auto [it, first] = cache.try_emplace(name);
    if (first) {
        std::string error;
        if (!gfx::read_model(TERRAFORMA_SOURCE_DIR "/assets/models/props/" + name + ".glb", it->second, error))
            report_check_failure(__FILE__, __LINE__, name + " nao carregou: " + error);
    }
    REQUIRE(it->second.levels.size() == 2);
    return it->second;
}

struct Box { Vector3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f}; };

// Limites do nivel de perto; com `bone`, so' da parte.
Box bounds(const gfx::ModelData& model, const char* bone = nullptr, float above = -1e9f) {
    const int only = bone ? model.skeleton.bone(bone) : -1;
    if (bone) REQUIRE(only >= 0);
    Box box;
    for (const gfx::ModelVertex& v : model.levels[0].vertices) {
        if ((bone && v.bones[0] != only) || v.position.y < above) continue;
        box.lo = Vector3Min(box.lo, v.position);
        box.hi = Vector3Max(box.hi, v.position);
    }
    return box;
}

size_t triangles(const gfx::ModelData& model, int level) { return model.levels[(size_t)level].indices.size()/3; }

Vector3 pivot(const gfx::ModelData& model, const char* bone) {
    const int index = model.skeleton.bone(bone);
    REQUIRE(index >= 0);
    anim::Joint world[anim::kMaxBones];
    anim::to_model(model.skeleton, model.skeleton.rest, world);
    return world[index].position;
}

}  // namespace

TEST(objetos, malhas_sem_defeito) {
    for (const PropInfo& info : prop_list()) {
        CASE(info.name);
        const gfx::ModelData& model = model_of(info.name);
        CHECK_LE((int)triangles(model, 0), info.triangles);
        CHECK_LE(triangles(model, 1), triangles(model, 0));
        for (const auto& level : model.levels) {
            int bad_normals = 0, flat = 0, inverted = 0, bad_materials = 0;
            for (const gfx::ModelVertex& v : level.vertices) {
                if (!(std::fabs(Vector3Length(v.normal) - 1.0f) < 0.02f)) ++bad_normals;
                const int material = (int)(v.material*16.0f);
                if (material < 0 || material > 10 || !(v.wear >= 0.0f && v.wear <= 1.0f)) ++bad_materials;
            }
            for (size_t i = 0; i + 2 < level.indices.size(); i += 3) {
                const auto& a = level.vertices[level.indices[i]];
                const auto& b = level.vertices[level.indices[i + 1]];
                const auto& c = level.vertices[level.indices[i + 2]];
                const Vector3 n = Vector3CrossProduct(Vector3Subtract(b.position, a.position), Vector3Subtract(c.position, a.position));
                if (!(Vector3Length(n) > 1e-12f)) { ++flat; continue; }
                // O descarte de faces de tras depende do sentido do triangulo.
                if (Vector3DotProduct(n, Vector3Add(a.normal, Vector3Add(b.normal, c.normal))) < 0.0f) ++inverted;
            }
            CHECK_EQ(bad_normals, 0);
            CHECK_EQ(bad_materials, 0);
            CHECK_EQ(flat, 0);
            CHECK_EQ(inverted, 0);
        }
    }
}

// Partes moveis giram nos eixos do modelo: o repouso de todo osso e' sem giro.
// A placa pula as faces de tras so' das pecas fechadas: uma folha solta entre elas viraria um vao na tela.
TEST(objetos, folha_solta_nao_passa_por_peca_fechada) {
    std::vector<gfx::ModelVertex> vertices;
    std::vector<uint32_t> indices;
    auto triangle = [&](Vector3 a, Vector3 b, Vector3 c, uint8_t bone = 0) {
        for (const Vector3& p : {a, b, c}) {
            gfx::ModelVertex v{};
            v.position = p;
            v.bones[0] = bone;
            v.weights[0] = 255;
            indices.push_back((uint32_t)vertices.size());
            vertices.push_back(v);
        }
    };
    auto pyramid = [&](float x, bool inside_out, uint8_t last_bone) {
        const Vector3 o{x, 0, 0}, a{x + 1, 0, 0}, b{x, 1, 0}, c{x, 0, 1};
        auto face = [&](Vector3 p, Vector3 q, Vector3 r, uint8_t bone = 0) { inside_out ? triangle(p, r, q, bone) : triangle(p, q, r, bone); };
        face(o, b, a);
        face(o, a, c);
        face(o, c, b);
        face(a, b, c, last_bone);
    };
    triangle({9, 0, 0}, {10, 0, 0}, {9, 1, 0});
    pyramid(0, false, 0);
    pyramid(3, true, 0);
    pyramid(6, false, 1);
    const size_t all = indices.size();

    const int closed = gfx::closed_parts_first(vertices, indices);
    CHECK_EQ(closed, 12);
    CHECK_EQ(indices.size(), all);
    for (int i = 0; i < closed; ++i) CHECK_LE(vertices[indices[(size_t)i]].position.x, 1.0f);
    std::sort(indices.begin(), indices.end());
    for (size_t i = 0; i < all; ++i) CHECK_EQ((size_t)indices[i], i);
}

TEST(objetos, partes_sem_giro_no_repouso) {
    for (const PropInfo& info : prop_list()) {
        CASE(info.name);
        const anim::Skeleton& skeleton = model_of(info.name).skeleton;
        for (int i = 0; i < skeleton.count(); ++i) CHECK_NEAR(std::fabs(skeleton.rest.local[i].rotation.w), 1.0f, 1e-4f);
    }
}

// O modelo tem de cobrir a casca de colisao (meio tile menor que a peca) e nao pode passar muito dela.
TEST(objetos, base_nas_medidas_da_colisao) {
    size_t total = 0;
    for (int i = 0; i < kExteriorCount; ++i) {
        const ExtPiece& p = kExterior[i];
        CASE(p.model << " em " << p.dx << ", " << p.dz);
        const gfx::ModelData& model = model_of(p.model);
        total += triangles(model, 0);
        const Box box = bounds(model);
        CHECK_LE(box.lo.y, -0.05f);                         // enterrado, sem fresta no chao
        if (p.shape == ExtShape::Drum) {
            const float top = p.height + p.radius*p.dome_ratio;
            for (float side : {box.hi.x, -box.lo.x, box.hi.z, -box.lo.z}) CHECK_GE(side, p.radius - 0.10f);
            CHECK_GE(box.hi.y, top - 0.10f);
        } else if (p.shape == ExtShape::Tube) {
            CHECK_NEAR(box.hi.z - box.lo.z, p.len, 0.10f);
            CHECK_GE(box.hi.x, p.radius - 0.05f);
            CHECK_GE(box.hi.y, p.height*0.55f + p.radius - 0.05f);
        } else {
            CHECK_NEAR(box.hi.y, p.height + 1.55f, 0.12f);  // a lampada fica no halo que o jogo desenha
        }
    }
    CHECK_LE(total, (size_t)90000);
}

// Um modulo ocupa um tile: o desenho pode passar pouco dele, senao o jogador atravessa a peca.
TEST(objetos, modulos_cabem_na_vaga) {
    for (const PropInfo& info : prop_list()) {
        if (std::strncmp(info.name, "mod_", 4) != 0) continue;
        CASE(info.name);
        const Box box = bounds(model_of(info.name));
        for (float side : {box.hi.x, -box.lo.x, box.hi.z, -box.lo.z}) CHECK_LE(side, 0.86f);
        CHECK_LE(box.hi.y, 2.4f);
        if (!std::strstr(info.name, "_glass")) CHECK_LE(box.lo.y, -0.1f);
    }
    for (const auto& [name, part] : {std::pair{"mod_generator", "fan"}, {"mod_water", "pump"}, {"mod_oxygen", "fan"}, {"mod_terraformer", "ring0"},
                                     {"mod_terraformer", "ring1"}, {"mod_terraformer", "ring2"}, {"mod_scaffold", "deck"}})
        CHECK_GE(model_of(name).skeleton.bone(part), 0);
}

TEST(objetos, equipamento_termina_na_ponta) {
    for (const char* name : {"pistol_mk1", "pistol_mk2", "pistol_mk3"}) {
        CASE(name);
        const gfx::ModelData& model = model_of(name);
        const Box box = bounds(model);
        CHECK_LE(box.hi.z, kPistolMuzzle.z);
        CHECK_GE(box.hi.z, kPistolMuzzle.z - 0.03f);
        CHECK_GE(model.skeleton.bone("gold"), 0);
        CHECK_LE(box.hi.x, 0.06f);
    }
    const gfx::ModelData& drill = model_of("drill");
    CHECK_NEAR(bounds(drill).hi.z, kToolTip.z, 0.005f);
    for (const char* bit : {"bit0", "bit1", "bit2"}) {
        CHECK_NEAR(pivot(drill, bit).x, kToolTip.x, 1e-4f);
        CHECK_NEAR(pivot(drill, bit).y, kToolTip.y, 1e-4f);
    }
}

TEST(objetos, campanha_tem_as_partes) {
    for (const auto& [name, part] : {std::pair{"camp_lander", "light_cool"}, {"camp_lander", "light_red"}, {"camp_crate", "lid"}, {"camp_cargo", "door"},
                                     {"camp_panel", "screen_cool"}, {"camp_panel", "screen_amber"}, {"aurora_recorder", "recorder"}})
        CHECK_GE(model_of(name).skeleton.bone(part), 0);
    // O casco cobre os discos de colisao de campaign_props.cpp: 9,6 m ao longo de X, eixo em z = -4,6.
    const Box hull = bounds(model_of("aurora_hull"));
    CHECK_LE(hull.lo.x, -4.8f);
    CHECK_GE(hull.hi.x, 4.8f);
    CHECK_LE(hull.lo.z, -6.6f);
    CHECK_LE(hull.lo.y, -0.5f);
    CHECK_LE(hull.hi.y, 3.6f);
}

// O rover e' dirigido por outra parte do jogo: nos, encaixes e medidas sao o contrato.
TEST(objetos, rover_nos_e_medidas) {
    const gfx::ModelData& rover = model_of("rover");
    const anim::Skeleton& skeleton = rover.skeleton;
    for (const char* bone : {"body", "rocker_l", "rocker_r", "bogie_l", "bogie_r", "steer"}) {
        CASE(bone);
        CHECK_GE(skeleton.bone(bone), 0);
    }
    for (const char* socket : {"seat_l", "seat_r", "headlight_l", "headlight_r", "cargo", "exhaust_l", "exhaust_r"}) {
        CASE(socket);
        CHECK(skeleton.socket(socket) != nullptr);
    }
    const Box all = bounds(rover);
    CHECK_NEAR(all.hi.z - all.lo.z, 3.4f, 0.25f);
    CHECK_NEAR(all.hi.x - all.lo.x, 2.2f, 0.15f);
    CHECK_NEAR(all.lo.y, 0.0f, 0.02f);

    float last_z[2] = {1e9f, 1e9f};
    for (int i = 0; i < 6; ++i) {
        CASE("wheel" << i);
        const std::string bone = "wheel" + std::to_string(i);
        const Vector3 hub = pivot(rover, bone.c_str());
        const Box wheel = bounds(rover, bone.c_str());
        CHECK_EQ(hub.x > 0.0f, i%2 == 0);                   // pares a' esquerda (+X)
        CHECK_LE(hub.z, last_z[i%2] - 0.5f);                // de frente para tras
        last_z[i%2] = hub.z;
        const float radius = 0.5f*(wheel.hi.y - wheel.lo.y);
        CHECK_NEAR(radius, 0.42f, 0.10f);
        CHECK_NEAR(hub.y, 0.5f*(wheel.hi.y + wheel.lo.y), 0.01f);
        CHECK_NEAR(hub.z, 0.5f*(wheel.hi.z + wheel.lo.z), 0.01f);
        CHECK_NEAR(wheel.lo.y, 0.0f, 0.02f);                // as seis no chao
        const int parent = skeleton.parents[(size_t)skeleton.bone(bone.c_str())];
        const std::string arm = skeleton.names[(size_t)parent];
        CHECK_EQ(arm, std::string(i < 2 ? "rocker_" : "bogie_") + (i%2 == 0 ? "l" : "r"));
    }
}
