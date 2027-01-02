#include "terrain/terrain.h"

#include "game_clock.h"
#include "gfx/gl.h"
#include "physics/simulation.h"
#include "raymath.h"
#include "terrain/cpu_clock.h"
#include "terrain/gpu_clock.h"
#include "terrain/lava_fx.h"
#include "terrain/materials.h"
#include "terrain/plant_draw.h"
#include "terrain/rock_draw.h"
#include "terrain/schedule.h"
#include "terrain/workers.h"
#include "ui/map_texture.h"
#include "world.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>

namespace terrain {
namespace {

// Onde cada nível termina, em metros, por qualidade. O seguinte começa pelo menos 45 m (a diagonal de um
// bloco) depois do começo do deslize: assim os dois lados de uma borda têm a mesma altura.
struct Ranges { float end[kLevels - 1]; };
constexpr Ranges kRanges[] = {{{48, 100, 200, 350}}, {{64, 128, 256, 550}}, {{80, 160, 320, 800}}};
constexpr float kBlockDiagonal = 46.0f;
constexpr float kAhead = 48.0f;             // monta a malha de perto antes de precisar dela
constexpr float kKeep = 96.0f;              // e só a larga bem depois
constexpr int kUploadsPerFrame = 2;
constexpr int kInFlight = 8, kInFlightLoading = 96;

struct Cell {
    float low = 0.0f, high = 0.0f;
    float steep_x = 0.0f, steep_z = 0.0f;   // a maior subida por metro em cada eixo
    int slot = -1;                          // na malha de perto
    std::vector<LavaPoint> lava;
    unsigned water_array = 0, water_buffer = 0;
    int water_vertices = 0;
};

// Listas em ordem de bloco, e não de chegada das threads: a ordem do desenho não depende da pressa delas.
void put(std::vector<int>& list, int block) { list.insert(std::lower_bound(list.begin(), list.end(), block), block); }
void drop(std::vector<int>& list, int block) { list.erase(std::lower_bound(list.begin(), list.end(), block)); }

// Faixas de um desenho múltiplo, uma por nível.
// A malha distante guarda os blocos em ordem, e vizinhos de uma fileira saem num desenho só.
constexpr int kRowBlocks = 8;
struct Batch {
    struct Run { float away; int base, blocks; };
    std::vector<Run> runs;
    std::vector<int> counts, bases;
    std::vector<const void*> offsets;

    // De perto para longe: o morro da frente tapa o de trás antes de ele custar pixel.
    void prepare(int count, const void* offset) {
        std::sort(runs.begin(), runs.end(), [](const Run& a, const Run& b) { return a.away < b.away; });
        bases.clear();
        counts.clear();
        for (const Run& run : runs) {
            bases.push_back(run.base);
            counts.push_back(run.blocks*count);
        }
        offsets.assign(runs.size(), offset);
    }
};

// Soma a `total` o tempo até o fim do bloco.
class CpuSpan {
public:
    explicit CpuSpan(double& total) : m_total(total) {}
    ~CpuSpan() { m_total += thread_cpu_ms() - m_start; }
    CpuSpan(const CpuSpan&) = delete;
    CpuSpan& operator=(const CpuSpan&) = delete;

private:
    double& m_total;
    double m_start = thread_cpu_ms();
};

struct IndexRange { int first = 0, count = 0, surface_count = 0; };

class Renderer {
public:
    Renderer() : m_workers(std::clamp((int)std::thread::hardware_concurrency() - 1, 2, 7)) {}
    ~Renderer();

    void mark_dirty(int tx, int tz) { m_schedule.mark_dirty(tx, tz); }
    void update(const World& world, Vector3 eye, const Look& look);
    void draw(gfx::Pass pass);
    Cost take_cost();
    Stats stats;
    bool plants_shown = true;

private:
    void adopt(const World& world);
    void create_buffers();
    void create_maps(int width, int height);
    void resize_detail(int quality);
    void release_far_detail(Vec2 eye);
    int free_slot(Vec2 eye);
    void submit(const World& world, Vec2 eye, int limit);
    void accept(Result& result, Vec2 eye);
    void write_maps(int block, const Maps& maps);
    void flush_staging();
    void select(const float (&copy)[4], bool shadow);
    void draw_lava();
    void draw_ground(const Program& program, bool shadow);
    void draw_water(const Program& program);
    void upload_water(Cell& cell, const std::vector<GroundVertex>& vertices);
    void release_detail(int block);
    template <class Draw> void each_copy(const Program& program, const Draw& draw);
    float away_from(const Cell& cell, float x, float z) const;
    Vec2 water_fade() const { return {0.72f*kRanges[m_quality].end[kFineLevels - 1], 0.96f*kRanges[m_quality].end[kFineLevels - 1]}; }
    int level_of(float away, bool has_detail) const;
    float detail_radius() const { return kRanges[m_look.quality].end[kFineLevels - 1] + kAhead; }

    Workers m_workers;
    Schedule m_schedule;
    std::optional<unsigned long long> m_identity;
    std::vector<Cell> m_cells;
    std::vector<int> m_detailed;            // blocos com vaga na malha de perto
    std::vector<int> m_with_lava;
    std::optional<Smoking> m_smoking;       // vazio: a lava mudou
    std::vector<int> m_free_slots;
    int m_slots = 0, m_quality = -1;
    Look m_look;
    Vector3 m_eye{};

    Materials m_materials;
    Program m_ground, m_water, m_shadow, m_plain;
    LavaFx m_lava_fx;
    RockDraw m_rocks;
    PlantDraw m_plants;
    bool m_wild = false;                    // as malhas de perto já vêm com vegetação
    std::vector<KeepClear> m_keep_clear;
    double m_now = 0.0;
    GpuClock m_clock;
    std::vector<double> m_cpu;              // ms por quadro: atualizar e enviar os três passes
    double m_cpu_now = 0.0;
    std::vector<double> m_plants_cpu;       // só as plantas, já contadas em m_cpu
    double m_plants_cpu_now = 0.0;
    size_t m_bytes = 0;                     // malhas do solo, mapas e materiais
    bool m_loaded = false, m_textured = false;
    unsigned m_vertex_arrays[2] = {}, m_buffers[2] = {}, m_indices = 0;     // [0] perto, [1] longe
    unsigned m_maps[3] = {}, m_floor = 0;
    int m_map_width = 0, m_map_height = 0;
    std::vector<uint32_t> m_staging[3][kMapMips];       // mundo recém-carregado: sobe de uma vez só
    std::vector<uint8_t> m_staging_floor;
    IndexRange m_ranges[kLevels];
    Batch m_batches[kLevels];
};

std::unique_ptr<Renderer> s_renderer;
Stats s_last_stats;

void describe_vertices(unsigned vertex_array, unsigned buffer, unsigned indices) {
    glBindVertexArray(vertex_array);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(GroundVertex), (const void*)offsetof(GroundVertex, y));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_BYTE, GL_TRUE, sizeof(GroundVertex), (const void*)offsetof(GroundVertex, normal));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof(GroundVertex), (const void*)offsetof(GroundVertex, gx));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBindVertexArray(0);
}

Renderer::~Renderer() {
    glDeleteVertexArrays(2, m_vertex_arrays);
    glDeleteBuffers(2, m_buffers);
    glDeleteBuffers(1, &m_indices);
    glDeleteTextures(3, m_maps);
    glDeleteTextures(1, &m_floor);
    m_materials.unload();
    m_lava_fx.unload();
    m_rocks.unload();
    m_plants.unload();
    m_clock.unload();
    for (Cell& cell : m_cells) upload_water(cell, {});
    for (Program* program : {&m_ground, &m_water, &m_shadow, &m_plain}) program->unload();
}

void Renderer::create_buffers() {
    std::vector<uint16_t> indices;
    for (int level = 0; level < kLevels; ++level) {
        const bool fine = level < kFineLevels;
        const Topology topology = make_topology(fine ? kFineCells : kFarCells, 1 << (fine ? level : level - kFineLevels));
        m_ranges[level] = {(int)indices.size(), (int)topology.indices.size(), topology.surface_count};
        for (int block = 0; block < (fine ? 1 : kRowBlocks); ++block)
            for (const uint16_t index : topology.indices) indices.push_back((uint16_t)(index + block*kFarVertices));
    }
    glGenBuffers(1, &m_indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(indices.size()*sizeof(uint16_t)), indices.data(), GL_STATIC_DRAW);
    glGenBuffers(2, m_buffers);
    glGenVertexArrays(2, m_vertex_arrays);
    for (int i = 0; i < 2; ++i) describe_vertices(m_vertex_arrays[i], m_buffers[i], m_indices);
}

void Renderer::create_maps(int width, int height) {
    if (m_map_width == width && m_map_height == height) return;
    m_map_width = width;
    m_map_height = height;
    glDeleteTextures(3, m_maps);
    glDeleteTextures(1, &m_floor);
    glGenTextures(3, m_maps);
    glGenTextures(1, &m_floor);
    for (int i = 0; i < 3; ++i) {
        glBindTexture(GL_TEXTURE_2D, m_maps[i]);
        for (int mip = 0; mip < kMapMips; ++mip)
            glTexImage2D(GL_TEXTURE_2D, mip, GL_RGBA8, width >> mip, height >> mip, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, kMapMips - 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glBindTexture(GL_TEXTURE_2D, m_floor);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, width, height, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
}

// Mundo novo: descarta tudo o que era do anterior, inclusive o que as threads ainda montam.
void Renderer::adopt(const World& world) {
    m_identity = world.identity.number;
    m_workers.discard();
    m_schedule.reset(world.w, world.h);
    for (Cell& cell : m_cells) upload_water(cell, {});
    m_with_lava.clear();
    m_smoking.reset();
    m_cells.assign((size_t)m_schedule.count(), Cell{});
    m_rocks.resize(m_schedule.count());
    m_plants.resize(m_schedule.count());
    m_wild = false;
    m_quality = -1;
    const int width = m_schedule.columns()*kBlockTiles, height = m_schedule.rows()*kBlockTiles;
    create_maps(width, height);
    for (auto& map : m_staging)
        for (int mip = 0; mip < kMapMips; ++mip) map[mip].assign((size_t)(width >> mip)*(size_t)(height >> mip), 0);
    m_staging_floor.assign((size_t)width*(size_t)height, 0);
    glBindBuffer(GL_ARRAY_BUFFER, m_buffers[1]);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)((size_t)m_schedule.count()*kFarVertices*sizeof(GroundVertex)), nullptr, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void Renderer::resize_detail(int quality) {
    if (m_quality == quality) return;
    m_quality = quality;
    const float reach = (detail_radius() + kKeep)/(float)kBlockTiles + 1.5f;
    m_slots = std::min((int)std::ceil(kPi*reach*reach), m_schedule.count());
    m_free_slots.clear();
    for (int slot = m_slots - 1; slot >= 0; --slot) m_free_slots.push_back(slot);
    m_detailed.clear();
    for (int i = 0; i < (int)m_cells.size(); ++i) {
        m_cells[(size_t)i].slot = -1;
        upload_water(m_cells[(size_t)i], {});
        m_rocks.clear(i);
        m_plants.clear(i);
        m_schedule.forget_detail(i);
    }
    glBindBuffer(GL_ARRAY_BUFFER, m_buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)((size_t)m_slots*kFineVertices*sizeof(GroundVertex)), nullptr, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    const size_t texels = (size_t)m_map_width*(size_t)m_map_height;
    m_bytes = ((size_t)m_slots*kFineVertices + (size_t)m_schedule.count()*kFarVertices)*sizeof(GroundVertex) +
                      texels*4*3*4/3 + texels + m_materials.bytes();
}

void Renderer::release_far_detail(Vec2 eye) {
    for (size_t k = m_detailed.size(); k-- > 0;)
        if (m_schedule.distance(m_detailed[k], eye) >= detail_radius() + kKeep) release_detail(m_detailed[k]);
}

void Renderer::release_detail(int block) {
    Cell& cell = m_cells[(size_t)block];
    m_free_slots.push_back(cell.slot);
    cell.slot = -1;
    drop(m_detailed, block);
    upload_water(cell, {});
    m_rocks.clear(block);
    m_plants.clear(block);
    m_schedule.forget_detail(block);
}

void Renderer::upload_water(Cell& cell, const std::vector<GroundVertex>& vertices) {
    cell.water_vertices = (int)vertices.size();
    if (vertices.empty()) {
        if (cell.water_array) glDeleteVertexArrays(1, &cell.water_array);
        if (cell.water_buffer) glDeleteBuffers(1, &cell.water_buffer);
        cell.water_array = cell.water_buffer = 0;
        return;
    }
    if (!cell.water_array) {
        glGenVertexArrays(1, &cell.water_array);
        glGenBuffers(1, &cell.water_buffer);
        describe_vertices(cell.water_array, cell.water_buffer, 0);
    }
    glBindBuffer(GL_ARRAY_BUFFER, cell.water_buffer);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(vertices.size()*sizeof(GroundVertex)), vertices.data(), GL_DYNAMIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void Renderer::submit(const World& world, Vec2 eye, int limit) {
    for (const Schedule::Job& job : m_schedule.next(eye, detail_radius(), limit - m_workers.in_flight())) {
        auto region = std::make_unique<Region>(world, job.block % m_schedule.columns(), job.block / m_schedule.columns());
        m_workers.submit({job.block, job.version, job.detail, std::move(region), m_wild, m_keep_clear});
    }
}

void Renderer::write_maps(int block, const Maps& maps) {
    const int x = block % m_schedule.columns()*kBlockTiles, z = block / m_schedule.columns()*kBlockTiles;
    const std::array<uint32_t, kMapTexels>* sources[3] = {&maps.surface, &maps.soil_a, &maps.soil_b};
    const bool staged = !m_staging_floor.empty();
    for (int i = 0; i < 3; ++i) {
        const uint32_t* texels = sources[i]->data();
        if (!staged) glBindTexture(GL_TEXTURE_2D, m_maps[i]);
        for (int mip = 0; mip < kMapMips; ++mip) {
            const int side = kBlockTiles >> mip, width = m_map_width >> mip;
            if (staged) {
                for (int row = 0; row < side; ++row)
                    std::copy_n(texels + row*side, side, m_staging[i][mip].begin() + (std::ptrdiff_t)((z >> mip) + row)*width + (x >> mip));
            } else {
                glTexSubImage2D(GL_TEXTURE_2D, mip, x >> mip, z >> mip, side, side, GL_RGBA, GL_UNSIGNED_BYTE, texels);
            }
            texels += side*side;
        }
    }
    if (staged) {
        for (int row = 0; row < kBlockTiles; ++row)
            std::copy_n(maps.floor.begin() + row*kBlockTiles, kBlockTiles, m_staging_floor.begin() + (std::ptrdiff_t)(z + row)*m_map_width + x);
    } else {
        glBindTexture(GL_TEXTURE_2D, m_floor);
        glTexSubImage2D(GL_TEXTURE_2D, 0, x, z, kBlockTiles, kBlockTiles, GL_RED, GL_UNSIGNED_BYTE, maps.floor.data());
        glBindTexture(GL_TEXTURE_2D, 0);
    }
}

void Renderer::flush_staging() {
    if (m_staging_floor.empty()) return;
    for (int i = 0; i < 3; ++i) {
        glBindTexture(GL_TEXTURE_2D, m_maps[i]);
        for (int mip = 0; mip < kMapMips; ++mip) {
            glTexSubImage2D(GL_TEXTURE_2D, mip, 0, 0, m_map_width >> mip, m_map_height >> mip, GL_RGBA, GL_UNSIGNED_BYTE, m_staging[i][mip].data());
            m_staging[i][mip] = {};
        }
    }
    glBindTexture(GL_TEXTURE_2D, m_floor);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, m_map_width, m_map_height, GL_RED, GL_UNSIGNED_BYTE, m_staging_floor.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    m_staging_floor = {};
}

// Vaga na malha de perto; sem nenhuma livre, toma a do bloco mais longe.
int Renderer::free_slot(Vec2 eye) {
    if (m_free_slots.empty()) {
        release_detail(*std::max_element(m_detailed.begin(), m_detailed.end(),
                                         [&](int a, int b) { return m_schedule.distance(a, eye) < m_schedule.distance(b, eye); }));
    }
    const int slot = m_free_slots.back();
    m_free_slots.pop_back();
    return slot;
}

void Renderer::accept(Result& result, Vec2 eye) {
    write_maps(result.block, result.maps);
    Cell& cell = m_cells[(size_t)result.block];
    auto upload = [&](unsigned buffer, int place, const Ground& ground) {
        const size_t bytes = ground.vertices.size()*sizeof(GroundVertex);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)((size_t)place*bytes), (GLsizeiptr)bytes, ground.vertices.data());
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    };
    upload(m_buffers[1], result.block, result.far_ground);
    cell.low = result.far_ground.low;
    cell.high = result.far_ground.high;
    cell.steep_x = result.far_ground.steep_x;
    cell.steep_z = result.far_ground.steep_z;
    if (result.has_detail) {
        if (cell.slot < 0) {
            cell.slot = free_slot(eye);
            put(m_detailed, result.block);
        }
        upload(m_buffers[0], cell.slot, result.fine_ground);
        upload_water(cell, result.water);
        m_rocks.set(result.block, result.outcrops, std::move(result.stones));
        m_plants.set(result.block, std::move(result.plants), m_now);
        cell.low = std::min(cell.low, result.fine_ground.low);
        cell.high = std::max(cell.high, result.fine_ground.high);
        cell.steep_x = std::max(cell.steep_x, result.fine_ground.steep_x);
        cell.steep_z = std::max(cell.steep_z, result.fine_ground.steep_z);
    }
    if (!cell.lava.empty() || !result.lava.empty()) m_smoking.reset();
    if (cell.lava.empty() != result.lava.empty()) {
        if (cell.lava.empty()) put(m_with_lava, result.block);
        else drop(m_with_lava, result.block);
    }
    cell.lava = std::move(result.lava);
    m_schedule.accept(result.block, result.version, result.has_detail);
    ++stats.built;
}

void Renderer::update(const World& world, Vector3 eye, const Look& look) {
    if (m_cpu.size() < 256) m_cpu.push_back(m_cpu_now);
    m_cpu_now = 0.0;
    if (m_plants_cpu.size() < 256) m_plants_cpu.push_back(m_plants_cpu_now);
    m_plants_cpu_now = 0.0;
    const CpuSpan span(m_cpu_now);
    m_clock.next_frame();
    m_eye = eye;
    m_look = look;
    if (!m_loaded) {
        m_loaded = true;
        create_buffers();
        m_plain.load("terrain_plain.vs", "terrain_plain.fs");
        m_shadow.load("terrain_shadow.vs", "shadow.fs");
        m_ground.load("terrain.vs", "terrain.fs");
        m_water.load("terrain_water.vs", "terrain_water.fs");
        m_rocks.load();
        m_plants.load();
        m_textured = m_materials.load() && m_ground.ready() && m_water.ready() && m_shadow.ready();
    }
    const Vec2 at{eye.x, eye.z};
    const bool new_world = m_identity != world.identity.number;
    if (new_world) adopt(world);
    m_now = animation_cycle(1.0, 1e6);
    if (m_wild || look.growth.any()) {
        // A primeira planta do planeta, ou um lugar da campanha que mudou: os blocos já montados voltam à fila.
        std::vector<KeepClear> keep_clear = vegetation::keep_clear();
        if (!m_wild || keep_clear != m_keep_clear) m_schedule.refresh_detail();
        m_keep_clear = std::move(keep_clear);
        m_wild = true;
    }
    resize_detail(look.quality);
    release_far_detail(at);

    // Mundo novo monta inteiro aqui, com todas as threads, enquanto a tela é de carregamento. Com relógio
    // de passo fixo (modo de verificação) nada pode depender da pressa das threads: cada quadro espera a fila.
    if (new_world || game_clock_is_fixed()) {
        for (;;) {
            submit(world, at, kInFlightLoading);
            const std::unique_ptr<Result> result = m_workers.wait();
            if (!result) break;
            accept(*result, at);
        }
        flush_staging();
    } else {
        for (int i = 0; i < kUploadsPerFrame; ++i) {
            const std::unique_ptr<Result> result = m_workers.take();
            if (!result) break;
            accept(*result, at);
        }
        submit(world, at, kInFlight);
    }
    stats.waiting = m_schedule.waiting(at, detail_radius());
}

// Do olho até a caixa do bloco centrado em (x, z).
float Renderer::away_from(const Cell& cell, float x, float z) const {
    const float half = 0.5f*(float)kBlockTiles;
    const float dx = std::max(std::fabs(m_eye.x - x) - half, 0.0f), dz = std::max(std::fabs(m_eye.z - z) - half, 0.0f);
    const float dy = std::max({cell.low - m_eye.y, m_eye.y - cell.high, 0.0f});
    return std::sqrt(dx*dx + dy*dy + dz*dz);
}

// Sem a malha de perto na placa, serve a distante.
int Renderer::level_of(float away, bool has_detail) const {
    int level = has_detail ? 0 : kFineLevels;
    while (level < kLevels - 1 && away >= kRanges[m_quality].end[level]) ++level;
    return level;
}

// Só um trecho que sobe mais depressa que o raio do sol faz sombra no solo: a planície inteira fica de fora.
bool casts_shadow(const Cell& cell, Vector3 light) {
    constexpr float kSlack = 0.95f;             // o deslize entre dois níveis inclina a malha um pouco
    return cell.steep_x*std::fabs(light.x) + cell.steep_z*std::fabs(light.z) > kSlack*light.y;
}

void Renderer::select(const float (&copy)[4], bool shadow) {
    constexpr int kGroup = kRowBlocks;          // descarta de 256 em 256 m antes de olhar bloco a bloco
    const Vector3 light = gfx::light_direction();
    for (Batch& batch : m_batches) batch.runs.clear();
    const int columns = m_schedule.columns(), rows = m_schedule.rows();
    for (int gz = 0; gz < rows; gz += kGroup) {
        for (int gx = 0; gx < columns; gx += kGroup) {
            const float half = 0.5f*(float)(kGroup*kBlockTiles);
            const float cx = ((float)(gx*kBlockTiles) + half)*copy[0] + copy[2], cz = ((float)(gz*kBlockTiles) + half)*copy[1] + copy[3];
            const float reach = half*1.42f;
            if (std::hypot(cx - m_eye.x, cz - m_eye.z) > kHorizon + reach) continue;
            if (!gfx::visible({cx, 100.0f, cz}, std::hypot(reach, 130.0f))) continue;
            for (int bz = gz; bz < std::min(gz + kGroup, rows); ++bz) {
                int last_level = -1;            // do bloco à esquerda, se entrou no desenho
                for (int bx = gx; bx < std::min(gx + kGroup, columns); ++bx) {
                    const int index = bz*columns + bx;
                    const Cell& cell = m_cells[(size_t)index];
                    const float x = ((float)bx + 0.5f)*(float)kBlockTiles*copy[0] + copy[2], z = ((float)bz + 0.5f)*(float)kBlockTiles*copy[1] + copy[3];
                    const float rise = 0.5f*(cell.high - cell.low);
                    if ((shadow && !casts_shadow(cell, light)) || !gfx::visible({x, cell.low + rise, z}, std::sqrt(512.0f + rise*rise))) {
                        last_level = -1;
                        continue;
                    }
                    const float away = away_from(cell, x, z);
                    const int level = level_of(away, cell.slot >= 0);
                    std::vector<Batch::Run>& runs = m_batches[level].runs;
                    if (level >= kFineLevels && level == last_level) {
                        runs.back().away = std::min(runs.back().away, away);
                        ++runs.back().blocks;
                    } else {
                        runs.push_back({away, level < kFineLevels ? cell.slot*kFineVertices : index*kFarVertices, 1});
                    }
                    last_level = level;
                }
            }
        }
    }
}

void Renderer::draw_lava() {
    static LavaBlocks blocks;
    blocks.clear();
    if (!m_smoking) {
        for (const int i : m_with_lava) blocks.push_back(&m_cells[(size_t)i].lava);
        m_smoking = smoking_share(blocks);
        blocks.clear();
    }
    for (const int i : m_with_lava) {
        const Cell& cell = m_cells[(size_t)i];
        const Vector3 center{((float)(i%m_schedule.columns()) + 0.5f)*(float)kBlockTiles, cell.high, ((float)(i/m_schedule.columns()) + 0.5f)*(float)kBlockTiles};
        if (gfx::visible(center, 60.0f)) blocks.push_back(&cell.lava);      // com folga para a fumaça
    }
    m_lava_fx.draw(blocks, *m_smoking, m_eye);
}

// O mundo e, além de cada borda, a imagem dele no espelho: o planeta não acaba num precipício.
template <class Draw>
void Renderer::each_copy(const Program& program, const Draw& draw) {
    const float width = (float)m_map_width, height = (float)m_map_height;
    for (const int mz : {0, -1, 1}) {           // o mundo primeiro: ele tapa os espelhos
        for (const int mx : {0, -1, 1}) {
            const float copy[4] = {mx ? -1.0f : 1.0f, mz ? -1.0f : 1.0f, mx > 0 ? 2.0f*width : 0.0f, mz > 0 ? 2.0f*height : 0.0f};
            glUniform4fv(program.copy, 1, copy);
            draw(copy);
        }
    }
}

void Renderer::draw_ground(const Program& program, bool shadow) {
    glUniform1f(program.thaw, m_look.thaw);
    if (!shadow) {
        const vegetation::Growth growth = plants_shown ? m_look.growth : vegetation::Growth{};
        glUniform1f(program.growth, growth.planet);
        glUniform4fv(program.patches, vegetation::kMaxPatches, &growth.patches[0].x);
    }
    each_copy(program, [&](const float (&copy)[4]) {
        select(copy, shadow);
        for (int level = 0; level < kLevels; ++level) {
            Batch& batch = m_batches[level];
            if (batch.runs.empty()) continue;
            const IndexRange& range = m_ranges[level];
            // Na sombra a saia não serve para nada; na malha distante ela fica entre um bloco e o seguinte.
            const int count = shadow && level < kFineLevels ? range.surface_count : range.count;
            batch.prepare(count, (const void*)((size_t)range.first*sizeof(uint16_t)));
            const bool last = level == kLevels - 1;
            const float end = last ? 1e9f : kRanges[m_quality].end[level];
            const float start = last ? 1e8f : std::max(0.70f*end, level ? kRanges[m_quality].end[level - 1] + kBlockDiagonal : 0.0f);
            glUniform1i(program.level, level);
            glUniform2f(program.slide, std::min(start, end - 4.0f), end);
            glBindVertexArray(m_vertex_arrays[level < kFineLevels ? 0 : 1]);
            glMultiDrawElementsBaseVertex(GL_TRIANGLES, batch.counts.data(), GL_UNSIGNED_SHORT, batch.offsets.data(), (GLsizei)batch.bases.size(),
                                          batch.bases.data());
            if (shadow) continue;
            for (const Batch::Run& run : batch.runs) {
                stats.drawn += run.blocks;
                stats.triangles += run.blocks*count/3;
            }
        }
    });
}

void Renderer::draw_water(const Program& program) {
    each_copy(program, [&](const float (&copy)[4]) {
        for (const int i : m_detailed) {
            const Cell& cell = m_cells[(size_t)i];
            if (!cell.water_vertices) continue;
            const float x = ((float)(i%m_schedule.columns()) + 0.5f)*(float)kBlockTiles*copy[0] + copy[2];
            const float z = ((float)(i/m_schedule.columns()) + 0.5f)*(float)kBlockTiles*copy[1] + copy[3];
            const float rise = 0.5f*(cell.high - cell.low);
            if (away_from(cell, x, z) > water_fade().y || !gfx::visible({x, cell.low + rise, z}, std::sqrt(512.0f + rise*rise))) continue;
            glBindVertexArray(cell.water_array);
            glDrawArrays(GL_TRIANGLES, 0, cell.water_vertices);
        }
    });
}

void Renderer::draw(gfx::Pass pass) {
    if (m_cells.empty()) return;
    const CpuSpan span(m_cpu_now);
    const bool simple = gfx::mesh_shader().id == rlGetShaderIdDefault() || !m_textured;
    const bool shadow = pass == gfx::Pass::Shadow, water = pass == gfx::Pass::Transparent;
    if (simple && pass != gfx::Pass::Opaque) return;
    const Program& program = simple ? m_plain : shadow ? m_shadow : water ? m_water : m_ground;
    if (!program.ready()) return;
    if (pass == gfx::Pass::Opaque) stats.drawn = stats.triangles = 0;

    rlDrawRenderBatchActive();
    // Antes do solo: onde a planta tapa o chão, o material dele, que é caro, não chega a ser calculado.
    if (!simple && !water && plants_shown) {
        m_clock.begin(shadow ? GpuClock::ShadowPlants : GpuClock::Plants);
        const CpuSpan plants_span(m_plants_cpu_now);
        m_plants.draw(pass, {m_eye, kRanges[m_quality].end[kFineLevels - 1], m_quality, m_now, &m_look.growth});
        m_clock.end();
        if (!shadow) stats.plant_triangles = m_plants.triangles();
    }
    glUseProgram(program.shader.id);
    const Matrix mvp = MatrixMultiply(rlGetMatrixModelview(), rlGetMatrixProjection());
    glUniformMatrix4fv(program.mvp, 1, GL_FALSE, MatrixToFloatV(mvp).v);
    glUniform2f(program.water_fade, water_fade().x, water_fade().y);
    if (!shadow) {
        m_materials.bind();
        const unsigned maps[] = {m_maps[0], m_maps[1], m_maps[2], m_floor};
        for (int i = 0; i < 4; ++i) {
            glActiveTexture(GL_TEXTURE0 + kSurfaceUnit + (unsigned)i);
            glBindTexture(GL_TEXTURE_2D, maps[i]);
        }
        glActiveTexture(GL_TEXTURE0);
    }
    m_clock.begin(water ? GpuClock::Water : shadow ? GpuClock::ShadowGround : GpuClock::Ground);
    if (water) draw_water(program);
    else draw_ground(program, shadow);
    m_clock.end();
    if (!simple && !water) {
        m_clock.begin(shadow ? GpuClock::ShadowRocks : GpuClock::Rocks);
        m_rocks.draw(pass, m_eye, kRanges[m_quality].end[kFineLevels - 1]);
        m_clock.end();
    }
    glBindVertexArray(0);
    glUseProgram(0);
    if (water) draw_lava();
}

Cost Renderer::take_cost() {
    const auto gpu = m_clock.take_medians();
    auto take_median = [](std::vector<double>& samples) {
        if (samples.empty()) return 0.0;
        std::nth_element(samples.begin(), samples.begin() + (std::ptrdiff_t)(samples.size()/2), samples.end());
        const double median = samples[samples.size()/2];
        samples.clear();
        return median;
    };
    const double cpu = take_median(m_cpu);
    // Média: a escolha das plantas só é refeita em alguns quadros, e a mediana esconderia esses.
    double plants_cpu = 0.0;
    for (const double sample : m_plants_cpu) plants_cpu += sample/(double)m_plants_cpu.size();
    m_plants_cpu.clear();
    return {cpu, gpu[GpuClock::ShadowGround], gpu[GpuClock::ShadowRocks], gpu[GpuClock::Ground], gpu[GpuClock::Rocks], gpu[GpuClock::Water],
            (double)(m_bytes + m_rocks.bytes() + m_plants.bytes())/1048576.0, gpu[GpuClock::ShadowPlants], gpu[GpuClock::Plants], plants_cpu};
}

}  // namespace

Cost take_cost() { return s_renderer ? s_renderer->take_cost() : Cost{}; }

void update(const World& world, Vector3 eye, const Look& look) {
    if (!s_renderer) s_renderer = std::make_unique<Renderer>();
    s_renderer->update(world, eye, {std::clamp(look.quality, 0, 2), look.thaw, look.growth});
}

void draw(gfx::Pass pass) {
    if (s_renderer) s_renderer->draw(pass);
}

void shutdown() { s_renderer.reset(); }

void show_plants(bool shown) {
    if (s_renderer) s_renderer->plants_shown = shown;
}

bool draws(Block block) {
    return block == Block::Stone || block == Block::Coal || block == Block::Iron || block == Block::Copper || block == Block::Crystal || block == Block::Metal ||
           block == Block::Leaves || block == Block::Wood;
}

const Stats& stats() {
    if (s_renderer) s_last_stats = s_renderer->stats;
    return s_last_stats;
}

}  // namespace terrain

// Contrato com World (declarada em world.h): toda mudança de solo, altura ou pilha passa por aqui.
void terrain_mesh_mark_dirty(int tile_x, int tile_z) {
    ui::mapa_textura_marcar(tile_x, tile_z);
    if (terrain::s_renderer) terrain::s_renderer->mark_dirty(tile_x, tile_z);
    physics::ground_changed(tile_x, tile_z);
}
