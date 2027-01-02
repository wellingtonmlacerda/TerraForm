#include "terrain/schedule.h"

#include "terrain/block.h"
#include "terrain_surface.h"

#include <algorithm>
#include <cmath>

namespace terrain {

void Schedule::reset(int world_columns, int world_rows) {
    m_columns = (world_columns + kBlockTiles - 1)/kBlockTiles;
    m_rows = (world_rows + kBlockTiles - 1)/kBlockTiles;
    m_blocks.assign((size_t)m_columns*(size_t)m_rows, Block{});
}

void Schedule::mark_dirty(int tx, int tz) {
    if (m_blocks.empty()) return;
    // A borda de um bloco é a primeira coluna do seguinte: por isso o -1 no lado de baixo.
    auto first = [](int t) { return std::max(0, (t - kTerrainSurfaceReach - 1)/kBlockTiles); };
    auto last = [](int t, int count) { return std::min(count - 1, (t + kTerrainSurfaceReach)/kBlockTiles); };
    for (int bz = first(tz); bz <= last(tz, m_rows); ++bz)
        for (int bx = first(tx); bx <= last(tx, m_columns); ++bx) ++m_blocks[(size_t)(bz*m_columns + bx)].version;
}

void Schedule::refresh_detail() {
    for (Block& block : m_blocks)
        if (block.detail || block.building) ++block.version;
}

float Schedule::distance(int block, Vec2 eye) const {
    const float x0 = (float)(block%m_columns*kBlockTiles), z0 = (float)(block/m_columns*kBlockTiles);
    const float dx = std::max({x0 - eye.x, eye.x - x0 - (float)kBlockTiles, 0.0f});
    const float dz = std::max({z0 - eye.y, eye.y - z0 - (float)kBlockTiles, 0.0f});
    return std::hypot(dx, dz);
}

template <class Visit>
void Schedule::each_pending(Vec2 eye, float detail_radius, const Visit& visit) const {
    constexpr float kSide = (float)kBlockTiles;
    for (int bz = 0; bz < m_rows; ++bz) {
        const float z0 = (float)bz*kSide, dz = std::max({z0 - eye.y, eye.y - z0 - kSide, 0.0f});
        for (int bx = 0; bx < m_columns; ++bx) {
            const int index = bz*m_columns + bx;
            const Block& block = m_blocks[(size_t)index];
            bool pending = block.building || block.base < block.version;
            if (!pending && block.detail < block.version && dz < detail_radius) {
                const float x0 = (float)bx*kSide, dx = std::max({x0 - eye.x, eye.x - x0 - kSide, 0.0f});
                pending = dx*dx + dz*dz < detail_radius*detail_radius;
            }
            if (pending) visit(index, block);
        }
    }
}

std::vector<Schedule::Job> Schedule::next(Vec2 eye, float detail_radius, int count) {
    struct Candidate { float distance; int block; bool detail; };
    static std::vector<Candidate> candidates;
    candidates.clear();
    each_pending(eye, detail_radius, [&](int index, const Block& block) {
        if (block.building) return;
        const float away = distance(index, eye);
        candidates.push_back({away, index, away < detail_radius});
    });
    const size_t chosen = std::min(candidates.size(), (size_t)std::max(count, 0));
    std::partial_sort(candidates.begin(), candidates.begin() + (std::ptrdiff_t)chosen, candidates.end(),
                      [](const Candidate& a, const Candidate& b) { return a.distance != b.distance ? a.distance < b.distance : a.block < b.block; });
    std::vector<Job> jobs;
    for (size_t k = 0; k < chosen; ++k) {
        Block& block = m_blocks[(size_t)candidates[k].block];
        block.building = true;
        jobs.push_back({candidates[k].block, block.version, candidates[k].detail});
    }
    return jobs;
}

void Schedule::accept(int index, uint32_t version, bool detail) {
    Block& block = m_blocks[(size_t)index];
    block.building = false;
    block.base = version;
    if (detail) block.detail = version;
}

int Schedule::waiting(Vec2 eye, float detail_radius) const {
    int count = 0;
    each_pending(eye, detail_radius, [&count](int, const Block&) { ++count; });
    return count;
}

}  // namespace terrain
