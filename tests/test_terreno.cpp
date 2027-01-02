// Malha do solo (src/terrain/): blocos, níveis, fila e threads. Nada aqui abre janela.

#include "test_framework.h"

#include "terrain/block.h"
#include "terrain/schedule.h"
#include "terrain/workers.h"
#include "terrain_surface.h"
#include "world.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

using namespace terrain;

namespace {

constexpr int kSize = 4*kBlockTiles;

// Colinas, um penhasco, um lago, lava e um piso: o que muda a superfície e os mapas.
World make_world() {
    World world(kSize, kSize, 1, false);
    for (int z = 0; z < kSize; ++z) {
        for (int x = 0; x < kSize; ++x) {
            float h = 60.0f + 14.0f*std::sin((float)x*0.11f)*std::cos((float)z*0.07f) + 5.0f*std::sin((float)(x + 2*z)*0.23f);
            if (x > 70 && z < 60) h += 55.0f;
            const bool lake = std::hypot((float)x - 34.0f, (float)z - 90.0f) < 14.0f;
            world.set_height(x, z, (int16_t)(lake ? 40 : std::lround(h)));
            world.set_ground(x, z, lake ? Block::Water : x > 100 ? Block::Sand : Block::Dirt);
        }
    }
    for (int z = 20; z < 26; ++z)
        for (int x = 20; x < 60; ++x) world.set_ground(x, z, Block::Lava);
    return world;
}

bool same(const Result& a, const Result& b) {
    auto equal = [](const Ground& p, const Ground& q) {
        return p.vertices.size() == q.vertices.size() && std::memcmp(p.vertices.data(), q.vertices.data(), p.vertices.size()*sizeof(GroundVertex)) == 0;
    };
    return equal(a.fine_ground, b.fine_ground) && equal(a.far_ground, b.far_ground) && a.maps.surface == b.maps.surface &&
           a.maps.soil_a == b.maps.soil_a && a.maps.soil_b == b.maps.soil_b && a.maps.floor == b.maps.floor;
}

Request request_for(const World& world, int block, uint32_t version = 1) {
    return {block, version, true, std::make_unique<Region>(world, block%(kSize/kBlockTiles), block/(kSize/kBlockTiles))};
}

// Altura da borda leste (ou oeste) de um bloco em `level`, no ponto k da meia-grade, e do pé da saia ali.
struct Edge { float top, foot; };
Edge edge_at(const Ground& fine, const Ground& far_ground, int level, bool east, int k) {
    const bool detail = level < kFineLevels;
    const Ground& ground = detail ? fine : far_ground;
    const int cells = detail ? kFineCells : kFarCells, side = cells + 1;
    const float at = (float)k*(float)cells/(float)kFineCells;
    const int step = 1 << (detail ? level : level - kFineLevels), from = std::min((int)at/step*step, cells - step);
    const float t = (at - (float)from)/(float)step;
    auto lerp = [&](int first, int stride) {
        return ground.vertices[(size_t)(first + from*stride)].y*(1.0f - t) + ground.vertices[(size_t)(first + (from + step)*stride)].y*t;
    };
    return {lerp(east ? cells : 0, side), lerp(side*side + (east ? 3 : 2)*side, 1)};
}

}  // namespace

TEST(terreno, vertice_da_malha_coincide_com_o_chao_da_fisica) {
    const World world = make_world();
    for (int block = 0; block < 16; ++block) {
        CASE("bloco " << block);
        const Region region(world, block%4, block/4);
        const Ground ground = build_fine_ground(region);
        float worst = 0.0f;
        for (int gz = 0; gz <= kFineCells; ++gz)
            for (int gx = 0; gx <= kFineCells; ++gx) {
                const float x = (float)(region.bx()*kBlockTiles) + 0.5f*(float)gx, z = (float)(region.bz()*kBlockTiles) + 0.5f*(float)gz;
                worst = std::max(worst, std::fabs(ground.vertices[(size_t)(gz*(kFineCells + 1) + gx)].y - terrain_surface_y(world, x, z)));
            }
        CHECK_NEAR(worst, 0.0f, 0.001f);
    }
}

TEST(terreno, triangulo_da_malha_segue_a_diagonal_da_fisica) {
    const World world = make_world();
    const Region region(world, 1, 1);
    const Ground ground = build_fine_ground(region);
    const Topology topology = make_topology(kFineCells, 1);
    float worst = 0.0f;
    for (int i = 0; i < topology.surface_count; i += 3) {
        Vec3 center{};
        for (int k = 0; k < 3; ++k) {
            const GroundVertex& v = ground.vertices[topology.indices[(size_t)(i + k)]];
            center.x += ((float)(v.bx*kBlockTiles) + 0.5f*(float)v.gx)/3.0f;
            center.y += v.y/3.0f;
            center.z += ((float)(v.bz*kBlockTiles) + 0.5f*(float)v.gz)/3.0f;
        }
        worst = std::max(worst, std::fabs(center.y - terrain_surface_y(world, center.x, center.z)));
    }
    CHECK_NEAR(worst, 0.0f, 0.001f);
}

TEST(terreno, saia_cobre_a_diferenca_entre_niveis) {
    const World world = make_world();
    for (int bz = 0; bz < 4; ++bz) {
        for (int bx = 0; bx < 3; ++bx) {
            const Region left(world, bx, bz), right(world, bx + 1, bz);
            const Ground left_fine = build_fine_ground(left), left_far = build_far_ground(left);
            const Ground right_fine = build_fine_ground(right), right_far = build_far_ground(right);
            for (int a = 0; a < kLevels; ++a) {
                for (int b = 0; b < kLevels; ++b) {
                    CASE("blocos " << bx << "," << bz << " niveis " << a << " e " << b);
                    bool covered = true;
                    for (int k = 0; k <= kFineCells; ++k) {
                        const Edge p = edge_at(left_fine, left_far, a, true, k), q = edge_at(right_fine, right_far, b, false, k);
                        covered &= p.top >= q.top ? p.foot <= q.top : q.foot <= p.top;
                    }
                    CHECK(covered);
                }
            }
        }
    }
}

TEST(terreno, fim_do_deslize_e_a_malha_do_nivel_seguinte) {
    const World world = make_world();
    const Ground ground = build_fine_ground(Region(world, 2, 1));
    auto at = [&](int x, int z) -> const GroundVertex& { return ground.vertices[(size_t)(z*(kFineCells + 1) + x)]; };
    // Meio de aresta e centro de célula do nível 1, contra os vértices que ficam.
    CHECK_NEAR(at(5, 8).coarse_y, 0.5f*(at(4, 8).y + at(6, 8).y), 0.001f);
    CHECK_NEAR(at(8, 5).coarse_y, 0.5f*(at(8, 4).y + at(8, 6).y), 0.001f);
    CHECK_NEAR(at(1, 1).coarse_y, 0.5f*(at(0, 0).y + at(2, 2).y), 0.001f);
    CHECK_NEAR(at(3, 1).coarse_y, 0.5f*(at(4, 0).y + at(2, 2).y), 0.001f);
}

// A sombra pula o bloco que não sobe mais depressa que o raio do sol: a conta tem que valer para a malha de qualquer nível.
TEST(terreno, nenhum_nivel_sobe_mais_depressa_que_a_inclinacao_do_bloco) {
    const World world = make_world();
    for (int block = 0; block < 16; ++block) {
        CASE("bloco " << block);
        const Region region(world, block%4, block/4);
        const Ground fine = build_fine_ground(region), distant = build_far_ground(region);
        const float limit_x = std::max(fine.steep_x, distant.steep_x), limit_z = std::max(fine.steep_z, distant.steep_z);
        float over = 0.0f;
        for (int level = 0; level < kLevels; ++level) {
            const bool detail = level < kFineLevels;
            const Ground& ground = detail ? fine : distant;
            const int cells = detail ? kFineCells : kFarCells, step = 1 << (detail ? level : level - kFineLevels);
            const float metres = 0.5f*(float)(1 << level);
            auto at = [&](int x, int z) { return ground.vertices[(size_t)(z*(cells + 1) + x)].y; };
            for (int z = 0; z + step <= cells; z += step)
                for (int x = 0; x + step <= cells; x += step) {
                    over = std::max(over, std::fabs(at(x + step, z) - at(x, z))/metres - limit_x);
                    over = std::max(over, std::fabs(at(x, z + step) - at(x, z))/metres - limit_z);
                }
        }
        CHECK_NEAR(over, 0.0f, 0.001f);
    }

    World plain(kSize, kSize, 1, false);
    for (int z = 0; z < kSize; ++z)
        for (int x = 0; x < kSize; ++x) plain.set_height(x, z, 60);
    const Ground flat = build_fine_ground(Region(plain, 1, 1));
    CHECK_NEAR(flat.steep_x + flat.steep_z, 0.0f, 0.001f);
}

TEST(terreno, mudar_uma_coluna_refaz_so_os_blocos_ao_alcance) {
    World world = make_world();
    const Vec2 eye{0.0f, 0.0f};
    Schedule schedule;
    schedule.reset(kSize, kSize);
    auto settle = [&] {
        std::set<int> built;
        for (const Schedule::Job& job : schedule.next(eye, 1000.0f, 99)) {
            built.insert(job.block);
            schedule.accept(job.block, job.version, job.detail);
        }
        return built;
    };
    CHECK(settle().size() == 16u);
    CHECK(schedule.waiting(eye, 1000.0f) == 0);

    struct Change { int x, z; size_t blocks; };
    for (const Change change : {Change{48, 48, 1}, Change{33, 48, 2}, Change{64, 64, 4}, Change{58, 48, 2}, Change{0, 0, 1}}) {
        CASE("coluna " << change.x << "," << change.z);
        std::vector<std::unique_ptr<Result>> before;
        for (int block = 0; block < 16; ++block) before.push_back(build(request_for(world, block)));
        world.set_height(change.x, change.z, (int16_t)(world.height_at(change.x, change.z) + 9));
        schedule.mark_dirty(change.x, change.z);
        const std::set<int> rebuilt = settle();
        CHECK(rebuilt.size() == change.blocks);
        for (int block = 0; block < 16; ++block)
            if (!rebuilt.count(block)) CHECK(same(*before[(size_t)block], *build(request_for(world, block))));
    }
}

TEST(terreno, mudanca_durante_a_construcao_nao_se_perde) {
    World world = make_world();
    const Vec2 eye{48.0f, 48.0f};
    Schedule schedule;
    schedule.reset(kSize, kSize);
    Workers workers(2);
    const Schedule::Job first = schedule.next(eye, 1000.0f, 1).at(0);
    workers.submit(request_for(world, first.block, first.version));

    world.set_height(48, 48, 200);
    schedule.mark_dirty(48, 48);
    const auto stale = workers.wait();
    REQUIRE(stale != nullptr);
    schedule.accept(stale->block, stale->version, stale->has_detail);

    const Schedule::Job again = schedule.next(eye, 1000.0f, 1).at(0);
    CHECK(again.block == first.block);
    CHECK(again.version > first.version);
    workers.submit(request_for(world, again.block, again.version));
    const auto fresh = workers.wait();
    REQUIRE(fresh != nullptr);
    CHECK(same(*fresh, *build(request_for(world, again.block, again.version))));
    CHECK(!same(*fresh, *stale));
    schedule.accept(fresh->block, fresh->version, fresh->has_detail);
    CHECK(schedule.next(eye, 1000.0f, 1).at(0).block != first.block);
}

TEST(terreno, trocar_de_mundo_descarta_tudo) {
    const World old_world = make_world();
    World new_world = make_world();
    for (int i = 0; i < kSize; ++i) new_world.set_height(i, 10, 5);
    CHECK(new_world.identity.number != old_world.identity.number);
    const World copy = new_world;
    CHECK(copy.identity.number != new_world.identity.number);

    Workers workers(3);
    for (int block = 0; block < 16; ++block) workers.submit(request_for(old_world, block, 77));
    workers.discard();
    CHECK(workers.in_flight() == 0);
    workers.submit(request_for(new_world, 0, 1));
    const auto result = workers.wait();
    REQUIRE(result != nullptr);
    CHECK(result->version == 1u);
    CHECK(same(*result, *build(request_for(new_world, 0))));
    CHECK(workers.wait() == nullptr);

    Schedule schedule;
    schedule.reset(kSize, kSize);
    for (const Schedule::Job& job : schedule.next({}, 1000.0f, 99)) schedule.accept(job.block, job.version, job.detail);
    CHECK(schedule.waiting({}, 1000.0f) == 0);
    schedule.reset(kSize, kSize);
    CHECK(schedule.waiting({}, 1000.0f) == 16);
}

TEST(terreno, os_mais_perto_da_camera_vem_primeiro) {
    Schedule schedule;
    schedule.reset(kSize, kSize);
    const Vec2 eye{100.0f, 20.0f};
    float last = 0.0f;
    const auto jobs = schedule.next(eye, 40.0f, 16);
    CHECK(jobs.size() == 16u);
    for (const Schedule::Job& job : jobs) {
        const float away = schedule.distance(job.block, eye);
        CHECK(away >= last);
        CHECK(job.detail == (away < 40.0f));
        last = away;
    }
}

TEST(terreno, so_a_cratera_e_a_ponta_do_rio_soltam_fumaca) {
    World world(kSize, kSize, 1, false);
    for (int z = 0; z < kSize; ++z)
        for (int x = 0; x < kSize; ++x)
            if (std::hypot((float)x - 14.0f, (float)z - 14.0f) < 9.0f || (z >= 13 && z <= 15 && x >= 14 && x < 28) || (z == 14 && (x == 28 || x == 29)))
                world.set_ground(x, z, Block::Lava);
    int crater = 0, tip = 0;
    for (const LavaPoint& p : find_lava(Region(world, 0, 0))) {
        if (p.kind == LavaPoint::Crater) { ++crater; CHECK(p.x < 23.0f); }
        if (p.kind == LavaPoint::Tip) { ++tip; CHECK(p.x == 29.0f); }
    }
    CHECK(crater > 50);
    CHECK(tip == 1);
}
