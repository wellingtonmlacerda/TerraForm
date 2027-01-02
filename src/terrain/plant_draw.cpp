#include "terrain/plant_draw.h"

#include "gfx/gl.h"
#include "math_core.h"
#include "raymath.h"
#include "user_paths.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <string>

namespace terrain {
namespace {

// Depois dos atributos que a raylib usa na malha.
constexpr unsigned kPlaceAttribute = 10, kLookAttribute = 11, kLeanAttribute = 12, kRankAttribute = 13;

// Por qualidade gráfica: parte do tapete que se planta, alcance e distância dos níveis.
struct Quality { float carpet, reach, detail; };
constexpr Quality kQuality[] = {{0.40f, 0.65f, 0.70f}, {0.75f, 1.0f, 1.0f}, {1.0f, 1.25f, 1.25f}};

// Folga da lista guardada: quanto a câmera pode andar (m) e girar (rad) antes de escolher tudo de novo.
constexpr float kSlackMove = 0.7f, kSlackTurn = 0.05f;

constexpr float kSproutSeconds = 14.0f;         // o arbusto que surge em jogo cresce à vista

float reach_of(const PlantKind& kind, const PlantDraw::Scene& scene) { return std::min(kind.reach*kQuality[scene.quality].reach, scene.reach); }
// O mesmo que plant_scale em plant.glsl.
float reach_at(float reach, uint8_t rank) { return reach*(0.42f + 0.58f*(float)rank/255.0f); }

// Atlas de folhas em sRGB. Nos níveis menores a média do alfa afina a folha até sumir: cada nível é corrigido para
// que a mesma parte dele passe do corte.
unsigned load_leaves() {
    Image image = LoadImage((exe_dir() + "assets/textures/plants/leaves.png").c_str());
    if (!image.data) return 0;
    ImageFormat(&image, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
    int side = image.width;
    std::vector<uint8_t> level((const uint8_t*)image.data, (const uint8_t*)image.data + (size_t)image.width*(size_t)image.height*4);
    const bool square = image.width == image.height;
    UnloadImage(image);
    if (!square) return 0;

    // A cobertura é medida por quadros de 1/8 do atlas: cada casa tem a sua.
    static constexpr int kTiles = 8;
    auto coverage = [](const std::vector<uint8_t>& pixels, int width, int tx, int ty, float gain) {
        const int size = width/kTiles;
        int over = 0;
        for (int y = ty*size; y < (ty + 1)*size; ++y)
            for (int x = tx*size; x < (tx + 1)*size; ++x) over += (float)pixels[(size_t)(y*width + x)*4 + 3]*gain >= 127.5f;
        return (float)over/(float)(size*size);
    };
    float wanted[kTiles*kTiles];
    for (int i = 0; i < kTiles*kTiles; ++i) wanted[i] = coverage(level, side, i%kTiles, i/kTiles, 1.0f);

    unsigned id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    int mip = 0;
    for (;; ++mip) {
        std::vector<uint8_t> fixed = level;
        if (mip > 0 && side >= 2*kTiles) {
            const int size = side/kTiles;
            for (int i = 0; i < kTiles*kTiles; ++i) {
                if (wanted[i] <= 0.0f || wanted[i] >= 0.995f) continue;
                float low = 0.5f, high = 4.0f;
                for (int step = 0; step < 9; ++step) {
                    const float gain = 0.5f*(low + high);
                    (coverage(level, side, i%kTiles, i/kTiles, gain) < wanted[i] ? low : high) = gain;
                }
                for (int y = i/kTiles*size; y < (i/kTiles + 1)*size; ++y)
                    for (int x = i%kTiles*size; x < (i%kTiles + 1)*size; ++x) {
                        uint8_t& alpha = fixed[(size_t)(y*side + x)*4 + 3];
                        alpha = (uint8_t)std::min(255.0f, (float)alpha*high);
                    }
            }
        }
        glTexImage2D(GL_TEXTURE_2D, mip, GL_SRGB8_ALPHA8, side, side, 0, GL_RGBA, GL_UNSIGNED_BYTE, fixed.data());
        if (side <= 16) break;                  // abaixo disso uma casa invade a outra
        const int half = side/2;
        std::vector<uint8_t> next((size_t)half*(size_t)half*4);
        for (int y = 0; y < half; ++y) {
            for (int x = 0; x < half; ++x) {
                for (int c = 0; c < 4; ++c) {
                    auto at = [&](int dx, int dy) { return (int)level[(size_t)((2*y + dy)*side + 2*x + dx)*4 + (size_t)c]; };
                    next[(size_t)(y*half + x)*4 + (size_t)c] = (uint8_t)((at(0, 0) + at(1, 0) + at(0, 1) + at(1, 1) + 2)/4);
                }
            }
        }
        level = std::move(next);
        side = half;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, mip);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return id;
}

}  // namespace

void PlantDraw::load() {
    m_solid.load("plant.vs", "plant.fs");
    m_cutout.load("plant.vs", "plant_cutout.fs");
    m_shadow.load("plant_shadow.vs", "shadow.fs");
    m_shadow_cutout.load("plant_shadow.vs", "plant_shadow.fs");
    m_texture = load_leaves();
    for (List& list : m_view.lists) glGenBuffers(1, &list.buffer);
    m_ready = m_solid.ready() && m_cutout.ready() && m_shadow.ready() && m_shadow_cutout.ready() && m_texture;
    if (!m_texture) log_line("plantas: falta assets/textures/plants/leaves.png");
    for (int i = 0; i < kPlantCount; ++i) {
        const std::string name = plant_kind((Plant)i).file;
        m_models[i] = LoadModel((exe_dir() + "assets/models/plants/" + name + ".glb").c_str());
        if (m_models[i].meshCount < kLods) {
            log_line("planta ausente ou sem os tres niveis: %s", name.c_str());
            m_ready = false;
        }
        for (int mesh = 0; mesh < m_models[i].meshCount; ++mesh)
            m_model_bytes += (size_t)m_models[i].meshes[mesh].vertexCount*52 + (size_t)m_models[i].meshes[mesh].triangleCount*6;
    }
}

void PlantDraw::unload() {
    m_blocks.clear();
    for (Model& model : m_models) {
        if (model.meshCount) UnloadModel(model);
        model = {};
    }
    for (Program* program : {&m_solid, &m_cutout, &m_shadow, &m_shadow_cutout}) program->unload();
    glDeleteTextures(1, &m_texture);
    m_texture = 0;
    for (List& list : m_view.lists) {
        glDeleteBuffers(1, &list.buffer);
        list = {};
    }
}

void PlantDraw::resize(int blocks) {
    m_blocks.assign((size_t)blocks, Block{});
    ++m_revision;
}

void PlantDraw::clear(int block) {
    if (m_blocks[(size_t)block].any) ++m_revision;
    m_blocks[(size_t)block] = {};
}

std::vector<double> sprout_times(const std::vector<PlantSpot>& old, const std::vector<double>& old_since,
                                 const std::vector<PlantSpot>& spots, double now) {
    std::vector<double> since(spots.size(), -1e9);
    // Na água a folha sai do centro da coluna (menos de meio metro): o que identifica o bloco é a coluna.
    const auto column = [](const PlantSpot& s) { return std::pair{std::lround(s.z), std::lround(s.x)}; };
    for (size_t i = 0, k = 0; i < spots.size(); ++i) {
        const PlantSpot& spot = spots[i];
        // As duas listas seguem a mesma ordem, coluna a coluna.
        while (k < old.size() && column(old[k]) < column(spot)) ++k;
        const bool had = k < old.size() && column(old[k]) == column(spot);
        since[i] = had ? old_since[k] : spot.plant == Plant::Log ? -1e9 : now;
    }
    return since;
}

void PlantDraw::set(int index, Plants plants, double now) {
    Block& block = m_blocks[(size_t)index];
    ++m_revision;
    // O que não estava aqui na montagem anterior nasceu agora: brota. Na primeira montagem, tudo já existia.
    std::vector<double> since(plants.blocks.size(), -1e9);
    if (block.seen) since = sprout_times(block.plants.blocks, block.since, plants.blocks, now);
    block.plants = std::move(plants);
    block.since = std::move(since);
    block.seen = true;

    for (size_t cell = 0; cell < block.plants.cells.size(); ++cell) {
        Vector2 height{1e9f, -1e9f};
        for (const Plants::Run& run : block.plants.cells[cell]) {
            for (uint32_t i = run.first; i < run.first + run.count; ++i) {
                height.x = std::min(height.x, block.plants.carpet[i].y);
                height.y = std::max(height.y, block.plants.carpet[i].y);
            }
        }
        block.cell_height[cell] = height;
    }
    // Por espécie e do maior para o menor rank: de cada bloco só se olha o que chega até a câmera.
    std::vector<PlantSpot>& loose = block.plants.loose;
    std::stable_sort(loose.begin(), loose.end(), [](const PlantSpot& a, const PlantSpot& b) { return a.plant != b.plant ? a.plant < b.plant : a.rank > b.rank; });
    block.loose = {};
    for (size_t i = 0; i < loose.size(); ++i) {
        Plants::Run& run = block.loose[(size_t)loose[i].plant];
        if (!run.count++) run.first = (uint32_t)i;
    }
    block.any = !block.plants.loose.empty() || !block.plants.blocks.empty() || !block.plants.carpet.empty();
    block.low = {1e9f, 1e9f, 1e9f};
    block.high = {-1e9f, -1e9f, -1e9f};
    for (const std::vector<PlantSpot>* spots : {&block.plants.loose, &block.plants.blocks}) {
        for (const PlantSpot& s : *spots) {
            block.low = Vector3Min(block.low, {s.x, s.y, s.z});
            block.high = Vector3Max(block.high, {s.x, s.y, s.z});
        }
    }
}

size_t PlantDraw::bytes() const { return m_texture ? m_model_bytes + (size_t)1024*1024*4*4/3 : 0; }

bool PlantDraw::visible(Vector3 center, float radius, float away) const { return gfx::visible(center, radius + kSlackMove + kSlackTurn*away); }

bool PlantDraw::fresh(const List& list, const Scene& scene, int grown) const {
    if (list.revision != m_revision || list.sprouting || list.grown != grown || list.quality != scene.quality || list.reach != scene.reach) return false;
    if (Vector3Distance(list.eye, scene.eye) > kSlackMove) return false;
    const std::array<Vector4, 6>& planes = gfx::view_planes();
    for (size_t i = 0; i < planes.size(); ++i) {
        const Vector3 now{planes[i].x, planes[i].y, planes[i].z}, then{list.planes[i].x, list.planes[i].y, list.planes[i].z};
        // Quanto o plano andou medido na câmera; o resto vem do giro e cresce com a distância.
        const float moved = Vector3DotProduct(now, scene.eye) + planes[i].w - Vector3DotProduct(then, scene.eye) - list.planes[i].w;
        if (std::fabs(moved) > kSlackMove || Vector3Distance(now, then) > kSlackTurn) return false;
    }
    return true;
}

void PlantDraw::collect_carpet(const Block& block, int index, const Scene& scene) {
    const Quality& quality = kQuality[scene.quality];
    for (int plant = 0; plant < kCarpetPlants; ++plant) {
        const Plants::Run& run = block.plants.cells[(size_t)index][(size_t)plant];
        if (!run.count) continue;
        const PlantKind& kind = plant_kind((Plant)plant);
        const PlantSpot* spots = &block.plants.carpet[run.first];
        // Todo o capim da célula cabe em 8x8 m em volta do centro dela.
        const Vector2 height = block.cell_height[(size_t)index];
        const float cx = (std::floor(spots->x/(float)kCellTiles) + 0.5f)*(float)kCellTiles, cz = (std::floor(spots->z/(float)kCellTiles) + 0.5f)*(float)kCellTiles;
        const float half = 0.5f*(float)kCellTiles;
        const float dx = std::max(std::fabs(cx - scene.eye.x) - half, 0.0f), dz = std::max(std::fabs(cz - scene.eye.z) - half, 0.0f);
        const float dy = std::max({height.x - scene.eye.y, scene.eye.y - height.y, 0.0f});
        const float away = std::sqrt(dx*dx + dy*dy + dz*dz), nearest = std::max(away - kSlackMove, 0.0f), reach = reach_of(kind, scene);
        if (nearest >= reach) continue;
        const float rise = 0.5f*(height.y - height.x) + kind.height;
        if (!visible({cx, 0.5f*(height.x + height.y) + 0.5f*kind.height, cz}, std::sqrt(2.0f*half*half + rise*rise) + kind.radius, nearest + 2.0f*half)) continue;
        // Em ordem de rank: só os primeiros chegam até aqui, e só a parte que a qualidade planta.
        uint32_t count = run.count;
        while (count > 0 && reach_at(reach, spots[count - 1].rank) <= nearest) --count;
        count = std::min(count, (uint32_t)std::ceil((float)run.count*quality.carpet));
        const int lod = away < kind.near_lod*quality.detail ? 0 : away < kind.far_lod*quality.detail ? 1 : 2;
        m_buckets[plant][lod].insert(m_buckets[plant][lod].end(), spots, spots + count);
    }
}

void PlantDraw::pick(const PlantSpot& spot, const Scene& scene, bool shadow, float grown) {
    // São milhares por passe: primeiro a distância, sem raiz, depois a câmera.
    const PlantKind& kind = plant_kind(spot.plant);
    const float dx = spot.x - scene.eye.x, dy = spot.y - scene.eye.y, dz = spot.z - scene.eye.z, away = dx*dx + dy*dy + dz*dz;
    float reach = m_reach[(size_t)spot.plant];
    if (away >= reach*reach) return;
    reach = reach_at(reach_of(kind, scene), spot.rank) + kSlackMove;
    if (shadow) reach = std::min(kind.shadow, reach);
    if (away >= reach*reach) return;
    const float size = (float)spot.size/64.0f, half = 0.5f*kind.height*size;
    if (!visible({spot.x, spot.y + half, spot.z}, std::hypot(half, kind.radius*size) + 0.2f, std::sqrt(away))) return;
    const float detail = kQuality[scene.quality].detail;
    const float near_lod = kind.near_lod*detail, far_lod = kind.far_lod*detail;
    const int lod = away < near_lod*near_lod ? 0 : away < far_lod*far_lod ? 1 : 2;
    std::vector<PlantSpot>& bucket = m_buckets[(size_t)spot.plant][lod];
    bucket.push_back(spot);
    if (grown < 1.0f) bucket.back().size = (uint8_t)std::max(1.0f, (float)spot.size*grown);
}

void PlantDraw::collect_loose(const Block& block, const Scene& scene, bool shadow, float nearest) {
    // Sem folga para o que cresce pouco: o bloco em que nada brotou nem entra na conta.
    if (m_grown >= 0) {
        for (int plant = 0; plant < kPlantCount; ++plant) {
            const Plants::Run& run = block.loose[(size_t)plant];
            if (!run.count || m_reach[plant] <= nearest) continue;
            const float reach = reach_of(plant_kind((Plant)plant), scene);
            for (uint32_t i = run.first; i < run.first + run.count; ++i) {
                const PlantSpot& spot = block.plants.loose[i];
                if (reach_at(reach, spot.rank) <= nearest) break;           // daqui em diante, todas somem antes
                if ((int)spot.born <= m_grown) pick(spot, scene, shadow, 1.0f);
            }
        }
    }
    for (size_t i = 0; i < block.plants.blocks.size(); ++i) {
        const float t = clamp01((float)((scene.now - block.since[i])/kSproutSeconds));
        m_sprouting |= t < 1.0f;
        pick(block.plants.blocks[i], scene, shadow, 0.30f + 0.70f*t*(2.0f - t));
    }
}

void PlantDraw::rebuild(List& list, const Scene& scene, bool shadow, int grown) {
    m_grown = grown;
    m_sprouting = false;
    for (auto& lods : m_buckets)
        for (auto& bucket : lods) bucket.clear();
    for (int plant = 0; plant < kPlantCount; ++plant) m_reach[plant] = kSlackMove + (shadow ? std::min(plant_kind((Plant)plant).shadow, reach_of(plant_kind((Plant)plant), scene)) : reach_of(plant_kind((Plant)plant), scene));
    const float furthest = shadow ? 115.0f : scene.reach;
    for (const Block& block : m_blocks) {
        if (!block.any) continue;
        if (block.low.x <= block.high.x) {
            const float dx = std::max({block.low.x - scene.eye.x, scene.eye.x - block.high.x, 0.0f});
            const float dz = std::max({block.low.z - scene.eye.z, scene.eye.z - block.high.z, 0.0f});
            const Vector3 center = Vector3Scale(Vector3Add(block.low, block.high), 0.5f);
            const float nearest = std::max(std::hypot(dx, dz) - kSlackMove, 0.0f), size = Vector3Distance(block.low, block.high);
            if (nearest < furthest && visible(center, 0.5f*size + 6.0f, Vector3Distance(center, scene.eye))) collect_loose(block, scene, shadow, nearest);
        }
        if (shadow || block.plants.carpet.empty() || grown < 0) continue;
        const float reach = 90.0f*kQuality[scene.quality].reach + 46.0f;
        const PlantSpot& any = block.plants.carpet.front();
        if (std::hypot(any.x - scene.eye.x, any.z - scene.eye.z) > reach) continue;
        for (int cell = 0; cell < kCellsPerSide*kCellsPerSide; ++cell) collect_carpet(block, cell, scene);
    }
    m_upload.clear();
    for (const auto& lods : m_buckets)
        for (const auto& bucket : lods) m_upload.insert(m_upload.end(), bucket.begin(), bucket.end());
    for (int plant = 0; plant < kPlantCount; ++plant)
        for (int lod = 0; lod < kLods; ++lod) list.counts[(size_t)plant][(size_t)lod] = (int)m_buckets[plant][lod].size();
    glBindBuffer(GL_ARRAY_BUFFER, list.buffer);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(m_upload.size()*sizeof(PlantSpot)), m_upload.data(), GL_DYNAMIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    list.planes = gfx::view_planes();
    list.eye = scene.eye;
    list.reach = scene.reach;
    list.quality = scene.quality;
    list.grown = grown;
    list.revision = m_revision;
    list.sprouting = m_sprouting;
}

void PlantDraw::draw(gfx::Pass pass, const Scene& scene) {
    if (!m_ready || pass == gfx::Pass::Transparent) return;
    const bool shadow = pass == gfx::Pass::Shadow;
    // As cascatas vêm em ordem, antes da câmera. Se um dia não vierem, a lista só é refeita à toa.
    List& list = m_view.lists[shadow ? (size_t)(1 + m_view.cascade) : 0];
    m_view.cascade = shadow ? (m_view.cascade + 1)%gfx::kCascades : 0;
    int grown = -1;
    if (scene.growth->any()) {
        // Sem manchas, o que ainda não brotou no planeta não brotou em lugar nenhum.
        grown = (int)(scene.growth->planet*255.0f);
        for (const vegetation::Patch& patch : scene.growth->patches)
            if (patch.front > 0.0f) grown = 256;
    }
    if (!fresh(list, scene, grown)) rebuild(list, scene, shadow, grown);
    if (!shadow) m_triangles = 0;
    bool empty = true;
    for (const auto& lods : list.counts)
        for (const int count : lods) empty &= count == 0;
    if (empty) return;

    glActiveTexture(GL_TEXTURE0 + kPlantUnit);
    glBindTexture(GL_TEXTURE_2D, m_texture);
    glActiveTexture(GL_TEXTURE0);
    glBindBuffer(GL_ARRAY_BUFFER, list.buffer);

    const Matrix mvp = MatrixMultiply(rlGetMatrixModelview(), rlGetMatrixProjection());
    const vegetation::Growth& growth = *scene.growth;
    const Quality& quality = kQuality[scene.quality];
    const Program* current = nullptr;
    size_t offset = 0;
    for (int plant = 0; plant < kPlantCount; ++plant) {
        const PlantKind& kind = plant_kind((Plant)plant);
        const Program& program = kind.cutout ? (shadow ? m_shadow_cutout : m_cutout) : shadow ? m_shadow : m_solid;
        for (int lod = 0; lod < kLods; ++lod) {
            const int count = list.counts[(size_t)plant][(size_t)lod];
            if (!count) continue;
            if (current != &program) {
                current = &program;
                glUseProgram(program.shader.id);
                glUniformMatrix4fv(program.mvp, 1, GL_FALSE, MatrixToFloatV(mvp).v);
                glUniform1f(program.growth, growth.planet);
                glUniform4fv(program.patches, vegetation::kMaxPatches, &growth.patches[0].x);
                glUniform3f(program.walker, growth.walker.x, growth.walker.y, growth.walker.z);
            }
            glUniform4f(program.lod, kind.near_lod*quality.detail, kind.far_lod*quality.detail, reach_of(kind, scene), std::max(kind.span, 0.01f));
            glUniform4f(program.wind, growth.heading.x, growth.heading.y, growth.wind, kind.height);
            const Mesh& mesh = m_models[plant].meshes[lod];
            glBindVertexArray(mesh.vaoId);
            auto attribute = [&](unsigned slot, int size, unsigned type, size_t at) {
                glEnableVertexAttribArray(slot);
                glVertexAttribPointer(slot, size, type, type == GL_FLOAT ? GL_FALSE : GL_TRUE, sizeof(PlantSpot), (const void*)(offset + at));
                glVertexAttribDivisor(slot, 1);
            };
            attribute(kPlaceAttribute, 3, GL_FLOAT, offsetof(PlantSpot, x));
            attribute(kLookAttribute, 4, GL_UNSIGNED_BYTE, offsetof(PlantSpot, yaw));
            attribute(kLeanAttribute, 2, GL_BYTE, offsetof(PlantSpot, lean_x));
            attribute(kRankAttribute, 1, GL_UNSIGNED_BYTE, offsetof(PlantSpot, rank));
            glDrawElementsInstanced(GL_TRIANGLES, mesh.triangleCount*3, GL_UNSIGNED_SHORT, nullptr, count);
            offset += (size_t)count*sizeof(PlantSpot);
            if (!shadow) m_triangles += mesh.triangleCount*count;
        }
    }
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glUseProgram(0);
}

}  // namespace terrain
