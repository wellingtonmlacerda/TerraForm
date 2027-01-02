#include "terrain/rock_draw.h"

#include "gfx/gl.h"
#include "raymath.h"
#include "user_paths.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>

namespace terrain {
namespace {

// Depois dos atributos que a raylib usa na malha.
constexpr unsigned kPlaceAttribute = 10, kSizeAttribute = 11;

// Pedrisco só tem sombra bem perto: mais longe ela é menor que o texel do mapa.
constexpr float kPebbleShadow = 22.0f;

float stone_reach(const Stone& stone, float reach) {
    return stone.model < kPebbleModels ? 26.0f + 52.0f*stone.size : std::min(reach, 60.0f + 460.0f*stone.size);
}

}  // namespace

void RockDraw::load() {
    m_rock.load("terrain_rock.vs", "terrain_rock.fs");
    m_rock_shadow.load("terrain_rock.vs", "shadow.fs");
    m_stone.load("terrain_stone.vs", "terrain_stone.fs");
    m_stone_shadow.load("terrain_stone.vs", "shadow.fs");
    glGenBuffers(1, &m_instances);
    m_ready = m_rock.ready() && m_rock_shadow.ready() && m_stone.ready() && m_stone_shadow.ready();
    for (int i = 0; i < kModels; ++i) {
        const bool pebble = i < kPebbleModels;
        const std::string name = std::string(pebble ? "stone_0" : "boulder_0") + std::to_string((pebble ? i : i - kPebbleModels) + 1);
        m_models[i] = LoadModel((exe_dir() + "assets/models/props/" + name + ".glb").c_str());
        if (m_models[i].meshCount < kLods) {
            log_line("pedra do terreno ausente ou sem os tres niveis: %s", name.c_str());
            m_ready = false;
            continue;
        }
        for (int material = 0; material < m_models[i].materialCount; ++material) {
            for (const int map : {MATERIAL_MAP_ALBEDO, MATERIAL_MAP_NORMAL}) {
                Texture2D& texture = m_models[i].materials[material].maps[map].texture;
                if (texture.id <= 1) continue;
                GenTextureMipmaps(&texture);
                SetTextureFilter(texture, TEXTURE_FILTER_TRILINEAR);
            }
        }
    }
}

void RockDraw::unload() {
    for (int i = 0; i < (int)m_blocks.size(); ++i) clear(i);
    for (Model& model : m_models) {
        for (int material = 0; material < model.materialCount; ++material)
            for (const int map : {MATERIAL_MAP_ALBEDO, MATERIAL_MAP_NORMAL})
                if (model.materials[material].maps[map].texture.id > 1) UnloadTexture(model.materials[material].maps[map].texture);
        if (model.meshCount) UnloadModel(model);
        model = {};
    }
    for (Program* program : {&m_rock, &m_rock_shadow, &m_stone, &m_stone_shadow}) program->unload();
    glDeleteBuffers(1, &m_instances);
    m_instances = 0;
}

void RockDraw::resize(int blocks) {
    for (int i = 0; i < (int)m_blocks.size(); ++i) clear(i);
    m_blocks.assign((size_t)blocks, Block{});
    m_used.clear();
}

void RockDraw::clear(int index) {
    m_used.clear();
    Block& block = m_blocks[(size_t)index];
    if (block.vertex_array) {
        glDeleteVertexArrays(1, &block.vertex_array);
        glDeleteBuffers(2, block.buffers);
    }
    block = {};
}

void RockDraw::set(int index, const Outcrops& outcrops, std::vector<Stone> stones) {
    m_used.clear();
    Block& block = m_blocks[(size_t)index];
    block.stones = std::move(stones);
    std::sort(block.stones.begin(), block.stones.end(), [](const Stone& a, const Stone& b) { return stone_reach(a, 1e9f) > stone_reach(b, 1e9f); });
    if (!block.stones.empty()) {
        Vector3 low{1e9f, 1e9f, 1e9f}, high{-1e9f, -1e9f, -1e9f};
        for (const Stone& s : block.stones) {
            low = Vector3Min(low, {s.x, s.y, s.z});
            high = Vector3Max(high, {s.x, s.y, s.z});
        }
        block.stones_center = Vector3Scale(Vector3Add(low, high), 0.5f);
    }
    block.vertices = (int)outcrops.vertices.size();
    block.indices = (int)outcrops.indices.size();
    if (!block.indices) {
        if (block.vertex_array) {
            glDeleteVertexArrays(1, &block.vertex_array);
            glDeleteBuffers(2, block.buffers);
            block.vertex_array = 0;
        }
        return;
    }
    if (!block.vertex_array) {
        glGenVertexArrays(1, &block.vertex_array);
        glGenBuffers(2, block.buffers);
    }
    glBindVertexArray(block.vertex_array);
    glBindBuffer(GL_ARRAY_BUFFER, block.buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(outcrops.vertices.size()*sizeof(RockVertex)), outcrops.vertices.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(RockVertex), nullptr);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_BYTE, GL_TRUE, sizeof(RockVertex), (const void*)offsetof(RockVertex, normal));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof(RockVertex), (const void*)offsetof(RockVertex, ore));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, block.buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(outcrops.indices.size()*sizeof(uint32_t)), outcrops.indices.data(), GL_STATIC_DRAW);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    Vector3 low{1e9f, 1e9f, 1e9f}, high{-1e9f, -1e9f, -1e9f};
    for (const RockVertex& v : outcrops.vertices) {
        low = Vector3Min(low, {v.x, v.y, v.z});
        high = Vector3Max(high, {v.x, v.y, v.z});
    }
    block.center = Vector3Scale(Vector3Add(low, high), 0.5f);
    block.radius = 0.5f*Vector3Distance(low, high);
}

size_t RockDraw::bytes() const {
    size_t total = 0;
    for (const Block& block : m_blocks) total += (size_t)block.vertices*sizeof(RockVertex) + (size_t)block.indices*sizeof(uint32_t);
    return total;
}

void RockDraw::draw(gfx::Pass pass, Vector3 eye, float reach) {
    if (!m_ready || pass == gfx::Pass::Transparent) return;
    const bool shadow = pass == gfx::Pass::Shadow;
    if (m_used.empty())
        for (const Block& block : m_blocks)
            if (block.indices || !block.stones.empty()) m_used.push_back(&block);
    draw_outcrops(shadow, reach);
    draw_stones(shadow, eye, reach);
    glBindVertexArray(0);
    glUseProgram(0);
}

void RockDraw::draw_outcrops(bool shadow, float reach) {
    const Program& program = shadow ? m_rock_shadow : m_rock;
    glUseProgram(program.shader.id);
    glUniformMatrix4fv(program.mvp, 1, GL_FALSE, MatrixToFloatV(MatrixMultiply(rlGetMatrixModelview(), rlGetMatrixProjection())).v);
    glUniform2f(program.slide, 0.78f*reach, 0.94f*reach);
    for (const Block* used : m_used) {
        const Block& block = *used;
        if (!block.indices || !gfx::visible(block.center, block.radius)) continue;
        glBindVertexArray(block.vertex_array);
        glDrawElements(GL_TRIANGLES, block.indices, GL_UNSIGNED_INT, nullptr);
    }
}

void RockDraw::draw_stones(bool shadow, Vector3 eye, float reach) {
    for (auto& lods : m_buckets)
        for (auto& bucket : lods) bucket.clear();
    for (const Block* used : m_used) {
        const Block& block = *used;
        if (block.stones.empty()) continue;
        const float dx = std::max(std::fabs(block.stones_center.x - eye.x) - 16.0f, 0.0f), dz = std::max(std::fabs(block.stones_center.z - eye.z) - 16.0f, 0.0f);
        const float nearest = std::hypot(dx, dz);
        if (nearest > reach || !gfx::visible(block.stones_center, 30.0f)) continue;
        for (const Stone& stone : block.stones) {
            const bool pebble = stone.model < kPebbleModels;
            const float limit = stone_reach(stone, reach);
            if (limit <= nearest || (shadow && pebble && nearest > kPebbleShadow)) break;       // daqui em diante, todas menores
            const float away = Vector3Distance({stone.x, stone.y, stone.z}, eye);
            if (away >= limit || (shadow && pebble && (away > kPebbleShadow || stone.size < 0.45f))) continue;
            const float radius = stone_radius(stone);
            if (!gfx::visible({stone.x, stone.y, stone.z}, radius)) continue;
            // Encolhe até sumir no fim do alcance, em vez de apagar de uma vez.
            const float size = stone.size*(1.0f - std::max(0.0f, (away - 0.75f*limit)/(0.25f*limit)));
            const float detail = away/std::max(radius, 0.05f);          // distância em raios: tamanho na tela
            const int lod = shadow ? 2 - (detail < 14.0f) : detail < 16.0f ? 0 : detail < 52.0f ? 1 : 2;
            m_buckets[stone.model][lod].push_back({stone.x, stone.y, stone.z, stone.yaw, size, (float)stone.shade/255.0f});
        }
    }
    m_upload.clear();
    for (const auto& lods : m_buckets)
        for (const auto& bucket : lods) m_upload.insert(m_upload.end(), bucket.begin(), bucket.end());
    if (m_upload.empty()) return;

    const Program& program = shadow ? m_stone_shadow : m_stone;
    glUseProgram(program.shader.id);
    glUniformMatrix4fv(program.mvp, 1, GL_FALSE, MatrixToFloatV(MatrixMultiply(rlGetMatrixModelview(), rlGetMatrixProjection())).v);
    glBindBuffer(GL_ARRAY_BUFFER, m_instances);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(m_upload.size()*sizeof(Instance)), m_upload.data(), GL_STREAM_DRAW);
    size_t offset = 0;
    rlEnableBackfaceCulling();          // pedra é fechada; o resto da cena é desenhado sem descarte de faces
    for (int model = 0; model < kModels; ++model) {
        if (!shadow) {
            const MaterialMap* maps = m_models[model].materials[m_models[model].meshMaterial[0]].maps;
            glActiveTexture(GL_TEXTURE0 + kStoneColorUnit);
            glBindTexture(GL_TEXTURE_2D, maps[MATERIAL_MAP_ALBEDO].texture.id);
            glActiveTexture(GL_TEXTURE0 + kStoneNormalUnit);
            glBindTexture(GL_TEXTURE_2D, maps[MATERIAL_MAP_NORMAL].texture.id);
        }
        for (int lod = 0; lod < kLods; ++lod) {
            const std::vector<Instance>& bucket = m_buckets[model][lod];
            if (bucket.empty()) continue;
            const Mesh& mesh = m_models[model].meshes[lod];
            glBindVertexArray(mesh.vaoId);
            glEnableVertexAttribArray(kPlaceAttribute);
            glVertexAttribPointer(kPlaceAttribute, 4, GL_FLOAT, GL_FALSE, sizeof(Instance), (const void*)offset);
            glVertexAttribDivisor(kPlaceAttribute, 1);
            glEnableVertexAttribArray(kSizeAttribute);
            glVertexAttribPointer(kSizeAttribute, 2, GL_FLOAT, GL_FALSE, sizeof(Instance), (const void*)(offset + offsetof(Instance, size)));
            glVertexAttribDivisor(kSizeAttribute, 1);
            glDrawElementsInstanced(GL_TRIANGLES, mesh.triangleCount*3, GL_UNSIGNED_SHORT, nullptr, (GLsizei)bucket.size());
            offset += bucket.size()*sizeof(Instance);
        }
    }
    rlDisableBackfaceCulling();
    glActiveTexture(GL_TEXTURE0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

}  // namespace terrain
