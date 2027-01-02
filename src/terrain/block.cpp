#include "terrain/block.h"

#include "math_core.h"
#include "terrain_surface.h"

#include <algorithm>
#include <cmath>

namespace terrain {
namespace {

// A malha distante leva a superfície do lago no próprio relevo; um pouco abaixo do nível, para não
// disputar a profundidade com a malha de água na faixa em que as duas aparecem.
constexpr float kFarWaterDrop = 0.25f;

int8_t to_snorm(float v) { return (int8_t)std::lround(std::clamp(v, -1.0f, 1.0f)*127.0f); }

uint32_t to_unorm(float v) { return (uint32_t)(std::clamp(v, 0.0f, 1.0f)*255.0f + 0.5f); }

uint32_t pack(float r, float g, float b, float a) {
    return to_unorm(r) | to_unorm(g) << 8 | to_unorm(b) << 16 | to_unorm(a) << 24;
}

// Último nível em que existe o vértice (gx, gz), em passos da meia-grade.
int own_level(int gx, int gz) {
    int level = 0;
    while (level < kLevels - 1 && ((gx | gz) & (1 << level)) == 0) ++level;
    return level;
}

// Altura do ponto (gx, gz) na malha cujo passo é `step`, com a diagonal da meia-grade. Só vale para pontos
// da malha anterior: vértice, meio de aresta ou centro de célula.
template <class Height>
float height_on_grid(int gx, int gz, int step, const Height& height) {
    const int x0 = gx/step*step, z0 = gz/step*step;
    const bool on_x = gx == x0, on_z = gz == z0;
    if (on_x && on_z) return height(gx, gz);
    if (on_z) return 0.5f*(height(x0, gz) + height(x0 + step, gz));
    if (on_x) return 0.5f*(height(gx, z0) + height(gx, z0 + step));
    const bool even = ((x0/step + z0/step) & 1) == 0;
    return even ? 0.5f*(height(x0, z0) + height(x0 + step, z0 + step))
                : 0.5f*(height(x0 + step, z0) + height(x0, z0 + step));
}

// Altura de um ponto da borda na malha de passo `step`, qualquer que seja o ponto.
template <class Height>
float height_on_edge(int along, int step, const Height& height) {
    const int from = along/step*step;
    if (from == along) return height(along);
    const float t = (float)(along - from)/(float)step;
    return height(from)*(1.0f - t) + height(from + step)*t;
}

float far_height(const World& columns, int tx, int tz) {
    if (columns.get_ground(tx, tz) == Block::Water && !terrain_tile_is_rigid(columns, tx, tz))
        return (float)columns.height_at(tx, tz)*kHeightScale - kFarWaterDrop;
    return terrain_grid_y(columns, 2*tx, 2*tz);
}

// Saia: a borda repetida `drop` abaixo. Fecha o que sobrar entre blocos de níveis diferentes.
void add_skirt(Ground& ground, int cells, float drop) {
    const int side = cells + 1;
    auto add = [&](int x, int z) {
        GroundVertex v = ground.vertices[(size_t)(z*side + x)];
        v.y -= drop;
        v.coarse_y -= drop;
        ground.vertices.push_back(v);
    };
    for (int i = 0; i < side; ++i) add(i, 0);
    for (int i = 0; i < side; ++i) add(i, cells);
    for (int i = 0; i < side; ++i) add(0, i);
    for (int i = 0; i < side; ++i) add(cells, i);
}

void set_bounds(Ground& ground) {
    ground.low = 1e9f;
    ground.high = -1e9f;
    for (const GroundVertex& v : ground.vertices) {
        ground.low = std::min({ground.low, v.y, v.coarse_y});
        ground.high = std::max({ground.high, v.y, v.coarse_y});
    }
}

// Nível mais grosso é média deste: nunca sobe mais depressa.
void set_steepness(Ground& ground, int cells, float metres) {
    const int side = cells + 1;
    auto at = [&](int x, int z) { return ground.vertices[(size_t)(z*side + x)].y; };
    for (int z = 0; z < side; ++z) {
        for (int x = 0; x < side; ++x) {
            if (x < cells) ground.steep_x = std::max(ground.steep_x, std::fabs(at(x + 1, z) - at(x, z))/metres);
            if (z < cells) ground.steep_z = std::max(ground.steep_z, std::fabs(at(x, z + 1) - at(x, z))/metres);
        }
    }
}

}  // namespace

Topology make_topology(int cells, int step) {
    Topology out;
    const int side = cells + 1;
    auto index = [&](int x, int z) { return (uint16_t)(z*side + x); };
    auto triangle = [&](uint16_t a, uint16_t b, uint16_t c) { out.indices.insert(out.indices.end(), {a, b, c}); };
    for (int z = 0; z < cells; z += step) {
        for (int x = 0; x < cells; x += step) {
            const uint16_t a = index(x, z), b = index(x + step, z), c = index(x, z + step), d = index(x + step, z + step);
            if (((x/step + z/step) & 1) == 0) {
                triangle(a, d, b);
                triangle(a, c, d);
            } else {
                triangle(a, c, b);
                triangle(b, c, d);
            }
        }
    }
    out.surface_count = (int)out.indices.size();
    for (int edge = 0; edge < 4; ++edge) {
        for (int i = 0; i < cells; i += step) {
            auto top = [&](int k) { return edge == 0 ? index(k, 0) : edge == 1 ? index(k, cells) : edge == 2 ? index(0, k) : index(cells, k); };
            auto bottom = [&](int k) { return (uint16_t)(side*side + edge*side + k); };
            triangle(top(i), top(i + step), bottom(i));
            triangle(top(i + step), bottom(i + step), bottom(i));
        }
    }
    return out;
}

Region::Region(const World& world, int bx, int bz) : m_bx(bx), m_bz(bz), m_columns(kSide, kSide, world.seed, false) {
    // Fora do mapa repete a borda, como terrain_surface faz.
    for (int row = 0; row < kSide; ++row) {
        const size_t source = (size_t)std::clamp(world_z(row), 0, world.h - 1)*(size_t)world.w;
        for (int column = 0; column < kSide; ++column) {
            const size_t from = source + (size_t)std::clamp(world_x(column), 0, world.w - 1);
            const size_t to = (size_t)row*(size_t)kSide + (size_t)column;
            m_columns.tiles[to] = world.tiles[from];
            m_columns.ground[to] = world.ground[from];
            m_columns.heightmap[to] = world.heightmap[from];
            m_columns.stack_height[to] = world.stack_height[from];
        }
    }
}

Ground build_fine_ground(const Region& region) {
    constexpr int kBorder = 2, kSide = kFineCells + 1 + 2*kBorder;
    static_assert(Region::kMargin % 2 == 0, "margem ímpar troca a diagonal da meia-grade");
    std::vector<float> heights((size_t)kSide*(size_t)kSide);
    terrain_grid_fill(region.columns(), 2*Region::kMargin - kBorder, 2*Region::kMargin - kBorder, kSide, kSide, heights.data());
    auto fine = [&](int gx, int gz) { return heights[(size_t)(gz + kBorder)*(size_t)kSide + (size_t)(gx + kBorder)]; };

    constexpr int kFarStep = 1 << kFineLevels, kFarSide = kFarCells + 1;
    float far_y[kFarSide*kFarSide];
    for (int z = 0; z < kFarSide; ++z)
        for (int x = 0; x < kFarSide; ++x)
            far_y[z*kFarSide + x] = far_height(region.columns(), Region::kMargin + x*kFarStep/2, Region::kMargin + z*kFarStep/2);
    auto distant = [&](int gx, int gz) { return far_y[gz/kFarStep*kFarSide + gx/kFarStep]; };

    Ground ground;
    ground.vertices.reserve(kFineVertices);
    for (int gz = 0; gz <= kFineCells; ++gz) {
        for (int gx = 0; gx <= kFineCells; ++gx) {
            GroundVertex v{};
            v.y = fine(gx, gz);
            const int own = own_level(gx, gz);
            v.coarse_y = own + 1 < kFineLevels ? height_on_grid(gx, gz, 2 << own, fine) : height_on_grid(gx, gz, kFarStep, distant);
            // Diferença central sobre 1 m.
            const Vec3 n = vec3_normalize({fine(gx - 1, gz) - fine(gx + 1, gz), 1.0f, fine(gx, gz - 1) - fine(gx, gz + 1)});
            const float around = 0.25f*(fine(gx - 2, gz) + fine(gx + 2, gz) + fine(gx, gz - 2) + fine(gx, gz + 2));
            v.normal[0] = to_snorm(n.x);
            v.normal[1] = to_snorm(n.y);
            v.normal[2] = to_snorm(n.z);
            v.normal[3] = to_snorm(1.0f - std::clamp(0.7f*(around - v.y), 0.0f, 0.6f));
            v.gx = (uint8_t)gx;
            v.gz = (uint8_t)gz;
            v.bx = (uint8_t)region.bx();
            v.bz = (uint8_t)region.bz();
            ground.vertices.push_back(v);
        }
    }

    // Folga máxima entre dois níveis quaisquer ao longo das quatro bordas.
    float drop = 0.0f;
    for (int edge = 0; edge < 4; ++edge) {
        auto at = [&](int k, const auto& height) {
            return edge == 0 ? height(k, 0) : edge == 1 ? height(k, kFineCells) : edge == 2 ? height(0, k) : height(kFineCells, k);
        };
        auto near_edge = [&](int k) { return at(k, fine); };
        auto far_edge = [&](int k) { return at(k, distant); };
        for (int k = 0; k <= kFineCells; ++k) {
            float low = near_edge(k), high = low;
            for (int level = 1; level < kLevels; ++level) {
                const float y = level < kFineLevels ? height_on_edge(k, 1 << level, near_edge) : height_on_edge(k, 1 << level, far_edge);
                low = std::min(low, y);
                high = std::max(high, y);
            }
            drop = std::max(drop, high - low);
        }
    }
    set_steepness(ground, kFineCells, 0.5f);
    add_skirt(ground, kFineCells, drop + 0.1f);
    set_bounds(ground);
    return ground;
}

Ground build_far_ground(const Region& region) {
    constexpr int kStep = 1 << kFineLevels, kSide = kFarCells + 1;
    const World& columns = region.columns();
    float y[kSide*kSide];
    for (int z = 0; z < kSide; ++z)
        for (int x = 0; x < kSide; ++x) y[z*kSide + x] = far_height(columns, Region::kMargin + x*kStep/2, Region::kMargin + z*kStep/2);
    auto height = [&](int gx, int gz) { return y[gz/kStep*kSide + gx/kStep]; };

    Ground ground;
    ground.vertices.reserve(kFarVertices);
    for (int z = 0; z < kSide; ++z) {
        for (int x = 0; x < kSide; ++x) {
            GroundVertex v{};
            const int gx = x*kStep, gz = z*kStep;
            v.y = height(gx, gz);
            v.coarse_y = own_level(gx, gz) == kFineLevels ? height_on_grid(gx, gz, 2*kStep, height) : v.y;
            v.normal[1] = 127;
            v.normal[3] = 127;
            v.gx = (uint8_t)gx;
            v.gz = (uint8_t)gz;
            v.bx = (uint8_t)region.bx();
            v.bz = (uint8_t)region.bz();
            ground.vertices.push_back(v);
        }
    }

    // O vizinho pode ser um bloco de detalhe: compara com a altura crua da borda, coluna a coluna. Meio
    // metro cobre o que o filtro da superfície e a margem do lago tiram dela.
    float drop = 0.0f;
    for (int edge = 0; edge < 4; ++edge) {
        auto far_edge = [&](int k) { return edge == 0 ? height(k, 0) : edge == 1 ? height(k, kFineCells) : edge == 2 ? height(0, k) : height(kFineCells, k); };
        for (int k = 0; k <= kFineCells; k += 2) {
            const int along = Region::kMargin + k/2, across = Region::kMargin + ((edge & 1) ? kBlockTiles : 0);
            const bool horizontal = edge < 2;
            const float raw = (float)columns.height_at(horizontal ? along : across, horizontal ? across : along)*kHeightScale;
            for (int level = kFineLevels; level < kLevels; ++level) drop = std::max(drop, std::fabs(height_on_edge(k, 1 << level, far_edge) - raw));
        }
    }
    set_steepness(ground, kFarCells, 0.5f*(float)kStep);
    add_skirt(ground, kFarCells, 2.0f*drop + 0.5f);
    set_bounds(ground);
    return ground;
}

// ============= Mapas =============

namespace {

constexpr int kSide = Region::kSide, kMargin = Region::kMargin;
using Field = std::array<float, (size_t)kSide*(size_t)kSide>;

// Suaviza ao longo de uma direção sem atravessar degrau: a vizinha a 1 m ou mais de altura não conta. Os
// degraus de 0,25 m de uma encosta suave viravam curvas de nível na luz.
void smooth_along(Field& field, int stride, int radius) {
    const Field source = field;
    for (int row = 0; row < kSide; ++row) {
        for (int column = 0; column < kSide; ++column) {
            const int i = row*kSide + column, position = stride == 1 ? column : row;
            float sum = 0.0f, weight = 0.0f;
            for (int d = -std::min(radius, position); d <= std::min(radius, kSide - 1 - position); ++d) {
                const float y = source[(size_t)(i + d*stride)], away = y - source[(size_t)i];
                const float w = std::max(0.0f, 1.0f - away*away);
                sum += w*w*y;
                weight += w*w;
            }
            field[(size_t)i] = sum/weight;
        }
    }
}

// Distância, em colunas, até a mais próxima de `block`, com teto de `reach`.
Field distance_to(const World& columns, Block block, float reach) {
    Field distance;
    bool any = false;
    for (size_t i = 0; i < distance.size(); ++i) {
        const bool here = columns.ground[i] == block;
        any |= here;
        distance[i] = here ? 0.0f : reach;
    }
    if (!any) return distance;
    auto relax = [&](int x, int z, int dx, int dz, float step) {
        if (x + dx < 0 || z + dz < 0 || x + dx >= kSide || z + dz >= kSide) return;
        float& here = distance[(size_t)(z*kSide + x)];
        here = std::min(here, distance[(size_t)((z + dz)*kSide + x + dx)] + step);
    };
    for (int z = 0; z < kSide; ++z)
        for (int x = 0; x < kSide; ++x) { relax(x, z, -1, 0, 1.0f); relax(x, z, 0, -1, 1.0f); relax(x, z, -1, -1, 1.414f); relax(x, z, 1, -1, 1.414f); }
    for (int z = kSide - 1; z >= 0; --z)
        for (int x = kSide - 1; x >= 0; --x) { relax(x, z, 1, 0, 1.0f); relax(x, z, 0, 1, 1.0f); relax(x, z, 1, 1, 1.414f); relax(x, z, -1, 1, 1.414f); }
    return distance;
}

enum Soil { Sand, Rock, Snow, Ice, Basalt, Grass, Mud, Lava, Water, kSoils, Regolith = -1 };

Soil soil_of(Block block) {
    switch (block) {
        case Block::Sand:       return Sand;
        case Block::Stone:      return Rock;
        case Block::Snow:       return Snow;
        case Block::Ice:        return Ice;
        case Block::Basalt:     return Basalt;
        case Block::Grass:      return Grass;
        case Block::Lava:       return Lava;
        case Block::Water:      return Water;
        case Block::PlanterBed: return Mud;
        default:                return Regolith;
    }
}

FloorKind floor_of(Block block) {
    switch (block) {
        case Block::LandingPad: return FloorKind::LandingPad;
        case Block::BuildSlot:  return FloorKind::BuildSlot;
        case Block::BaseFloor:  return FloorKind::BaseFloor;
        case Block::PlanterBed: return FloorKind::Planter;
        default:                return FloorKind::None;
    }
}

// Cada redução é a média de 2x2 da anterior.
void reduce(std::array<uint32_t, kMapTexels>& map) {
    size_t from = 0;
    for (int side = kBlockTiles; side > 1; side /= 2) {
        const size_t to = from + (size_t)(side*side);
        for (int z = 0; z < side/2; ++z) {
            for (int x = 0; x < side/2; ++x) {
                const size_t a = from + (size_t)(2*z*side + 2*x);
                uint32_t out = 0;
                for (int shift = 0; shift < 32; shift += 8) {
                    const uint32_t sum = (map[a] >> shift & 255) + (map[a + 1] >> shift & 255) +
                                         (map[a + (size_t)side] >> shift & 255) + (map[a + (size_t)side + 1] >> shift & 255);
                    out |= (sum + 2)/4 << shift;
                }
                map[to + (size_t)(z*side/2 + x)] = out;
            }
        }
        from = to;
    }
}

}  // namespace

void build_maps(const Region& region, Maps& out) {
    const World& columns = region.columns();
    Field height;
    std::array<int8_t, (size_t)kSide*(size_t)kSide> soil;
    for (size_t i = 0; i < height.size(); ++i) {
        height[i] = (float)columns.heightmap[i]*kHeightScale;
        const Block top = columns.tiles[i];
        soil[i] = (int8_t)soil_of(top != Block::Air && is_ground_like(top) ? top : columns.ground[i]);
    }
    const Field raw = height;
    for (const int radius : {3, 2}) {
        smooth_along(height, 1, radius);
        smooth_along(height, kSide, radius);
    }
    const Field to_water = distance_to(columns, Block::Water, 6.0f), to_lava = distance_to(columns, Block::Lava, 6.0f);

    for (int z = 0; z < kBlockTiles; ++z) {
        for (int x = 0; x < kBlockTiles; ++x) {
            const int i = (z + kMargin)*kSide + x + kMargin;
            const size_t texel = (size_t)(z*kBlockTiles + x);
            auto y = [&](int dx, int dz) { return height[(size_t)(i + dz*kSide + dx)]; };
            const Vec3 n = vec3_normalize({0.5f*(y(-1, 0) - y(1, 0)), 1.0f, 0.5f*(y(0, -1) - y(0, 1))});

            // Quanto do céu o entorno tapa, a 2 e a 5 m.
            float shut = 0.0f;
            for (const int r : {2, 5}) {
                for (const auto& d : {std::pair{r, 0}, {-r, 0}, {0, r}, {0, -r}}) {
                    const float rise = raw[(size_t)(i + d.second*kSide + d.first)] - raw[(size_t)i];
                    shut += std::max(0.0f, rise - 0.25f)/(float)r;
                }
            }
            const float open = 1.0f/(1.0f + 0.22f*shut);

            float amount[kSoils] = {};
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int kind = soil[(size_t)(i + dz*kSide + dx)];
                    if (kind != Regolith) amount[kind] += (float)((2 - std::abs(dx))*(2 - std::abs(dz)))/16.0f;
                }
            }
            // Beira de água é barro molhado; beira de lava, rocha queimada.
            const float shore = smoothstep01(5.0f, 0.5f, to_water[(size_t)i]), scorched = smoothstep01(5.0f, 1.0f, to_lava[(size_t)i]);
            amount[Mud] += 0.85f*shore*(1.0f - amount[Snow] - amount[Ice] - amount[Lava]);
            amount[Basalt] += scorched*(1.0f - amount[Lava]);
            float total = 0.0f;
            for (int k = 0; k < Water; ++k) total += amount[k];
            const float scale = total > 1.0f ? 1.0f/total : 1.0f;
            for (int k = 0; k < Water; ++k) amount[k] *= scale;

            out.surface[texel] = pack((128.0f + 127.0f*n.x)/255.0f, (128.0f + 127.0f*n.z)/255.0f, open, amount[Water]);
            out.soil_a[texel] = pack(amount[Sand], amount[Rock], amount[Snow], amount[Ice]);
            out.soil_b[texel] = pack(amount[Basalt], amount[Grass], amount[Mud], amount[Lava]);
            const Block top = columns.tiles[(size_t)i];
            const FloorKind floor = floor_of(top);
            out.floor[texel] = (uint8_t)(floor != FloorKind::None ? floor : floor_of(columns.ground[(size_t)i]));
        }
    }
    reduce(out.surface);
    reduce(out.soil_a);
    reduce(out.soil_b);
}

// Pedido do jogador: fumaça só no pico do vulcão e na ponta do rio de lava. Quem diz o que é cada coluna são
// as vizinhas: na cratera quase todo o 7x7 em volta é lava, e na ponta do rio só há lava de um lado.
std::vector<LavaPoint> find_lava(const Region& region) {
    const World& columns = region.columns();
    std::vector<LavaPoint> points;
    for (int z = kMargin; z < kMargin + kBlockTiles; ++z) {
        for (int x = kMargin; x < kMargin + kBlockTiles; ++x) {
            if (columns.get_ground(x, z) != Block::Lava) continue;
            int around = 0, touching = 0;
            for (int dz = -3; dz <= 3; ++dz) {
                for (int dx = -3; dx <= 3; ++dx) {
                    if ((dx == 0 && dz == 0) || columns.get_ground(x + dx, z + dz) != Block::Lava) continue;
                    ++around;
                    touching += std::abs(dx) <= 1 && std::abs(dz) <= 1;
                }
            }
            const LavaPoint::Kind kind = around >= 40 ? LavaPoint::Crater : touching <= 1 ? LavaPoint::Tip : LavaPoint::Flow;
            points.push_back({(float)region.world_x(x), terrain_surface_y(columns, (float)x, (float)z), (float)region.world_z(z), kind});
        }
    }
    return points;
}

}  // namespace terrain
