#include "building_interaction.h"

#include "raylib_platform.h"
#include "math_core.h"
#include "noise.h"              // lerp
#include "blocks.h"
#include "textures.h"           // block_color
#include "config_types.h"       // MiningConfig/PlayerVisualConfig (types of the extern globals below)
#include "world.h"
#include "camera.h"
#include "actions.h"
#include "aim_camera.h"
#include "audio.h"
#include "anim/spring.h"
#include "game_state.h"
#include "rumble.h"
#include "session_state.h"
#include "player_physics.h"
#include "items_particles.h"
#include "vehicle/rover.h"
#include "ui_hud.h"             // g_hud_pointer_over_button
#include "ui/hud.h"
#include "modules_building.h"
#include "inventory_crafting.h"
#include "render_primitives.h"
#include "font.h"
#include "campaign/campaign.h"
#include "terrain_surface.h"
#include "creatures.h"          // try_fire_laser_pistol

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

// Mira, mineracao e colocacao no mundo.

// Definidos em main.cpp.
extern bool g_show_build_menu;
extern int g_build_menu_selection;
extern int g_base_x;
extern int g_base_y;
extern float g_base_energy;
extern float g_base_water;
extern float g_base_oxygen;
extern float g_base_food;
extern float g_base_integrity;
extern bool g_has_target;
extern int g_target_x;
extern int g_target_y;
extern bool g_target_in_range;
extern bool g_has_place_target;
extern int g_place_x;
extern int g_place_y;
extern bool g_place_in_range;
extern float g_place_cd;
extern int g_mine_block_x;
extern int g_mine_block_y;
extern float g_mine_progress;
extern int g_mine_hits;
extern float g_mine_hit_timer;
extern float g_terraform;
extern bool g_surface_dirty;
extern MiningConfig g_mining_cfg;
extern PlayerVisualConfig g_player_visual_cfg;

static constexpr float kBaseEnergyMax = 500.0f;
static constexpr float kBaseWaterMax = 200.0f;
static constexpr float kBaseOxygenMax = 200.0f;
static constexpr float kBaseFoodMax = 200.0f;
static constexpr float kBaseIntegrityMax = 100.0f;

static bool placeable_tile(Block b) {
    if (is_base_structure(b)) return false;
    if (is_module(b)) return false;
    // Colocar um bloco solido na agua desloca/preenche ela (estilo Minecraft) - a coluna vira
    // o bloco colocado, sem "fundacao flutuante" porque nao ha mais agua ali depois.
    if (b == Block::Air || b == Block::Water) return true;
    return !is_solid(b); // walkable pode ser substituido
}

static bool blocks_raycast(Block b) {
    if (b == Block::Air) return false;
    if (is_ground_like(b)) return true; // permite selecionar/minerar o chao corretamente
    if (b == Block::Water) return true;
    if (b == Block::Leaves) return true;
    if (is_base_structure(b)) return true;
    if (is_module(b)) return true;
    return is_solid(b);
}

static bool ray_aabb_hit(Vec3 ray_o, Vec3 ray_d, float ray_max, const Vec3& bmin, const Vec3& bmax, float& out_t) {
    float tmin = 0.0f;
    float tmax = ray_max;
    const float eps = 1e-6f;
    auto axis_test = [&](float ro, float rd, float mn, float mx) -> bool {
        if (std::fabs(rd) < eps) {
            return ro >= mn && ro <= mx;
        }
        float inv = 1.0f / rd;
        float t1 = (mn - ro) * inv;
        float t2 = (mx - ro) * inv;
        if (t1 > t2) std::swap(t1, t2);
        tmin = std::max(tmin, t1);
        tmax = std::min(tmax, t2);
        return tmin <= tmax;
    };

    if (!axis_test(ray_o.x, ray_d.x, bmin.x, bmax.x)) return false;
    if (!axis_test(ray_o.y, ray_d.y, bmin.y, bmax.y)) return false;
    if (!axis_test(ray_o.z, ray_d.z, bmin.z, bmax.z)) return false;

    out_t = (tmin >= 0.0f) ? tmin : tmax;
    return out_t >= 0.0f && out_t <= ray_max;
}

// O que esta' EM CIMA do solo da coluna: objeto e pilha numa caixa so' (mirar em qualquer altura de
// uma torre seleciona a torre), ou o arbusto.
static bool ray_hits_object(const World& world, Vec3 ray_o, Vec3 ray_d, float ray_max, int tx, int tz) {
    const Block object = object_block_at(world, tx, tz);
    const float stack = (float)world.stack_height_at(tx, tz);
    if (stack <= 0.0f && !blocks_raycast(object)) return false;

    const float base_y = terrain_grid_y(world, 2 * tx, 2 * tz);
    float bottom = base_y - 0.05f, top = base_y + get_block_height(object) + stack + 0.05f;
    if (stack <= 0.0f && object == Block::Leaves) {
        // O arbusto inteiro, do chao 'a copa; sobre a agua (saves antigos), a folha que boia.
        float level = 0.0f;
        const bool afloat = terrain_water_level(world, (float)tx, (float)tz, level) && level > base_y;
        bottom = afloat ? level - 0.10f : base_y + 0.05f;
        top = afloat ? level + 0.15f : base_y + 0.85f;
    }
    float hit_t = 0.0f;
    return ray_aabb_hit(ray_o, ray_d, ray_max, {tile_min(tx), bottom, tile_min(tz)}, {tile_max(tx), top, tile_max(tz)}, hit_t);
}

// Ponto dentro do solo ou da agua. O teto da coluna descarta quase todo o caminho do raio.
static bool inside_ground(const World& world, Vec3 p, int tx, int tz) {
    if (p.y > terrain_ceiling_y(world, tx, tz)) return false;
    float level = 0.0f;
    return p.y <= terrain_surface_y(world, p.x, p.z) || (terrain_water_level(world, p.x, p.z, level) && p.y <= level);
}

// O alvo ja' e' solido mas a coluna ainda tem espaco na pilha: colocar empilha em cima.
static bool g_place_is_stack = false;
SESSION_STATE(g_place_is_stack);

static bool placeable_tile_for_place(Block b) {
    if (is_base_structure(b)) return false;
    if (is_module(b)) return false;
    if (b == Block::Air || b == Block::Water) return true;
    return !is_solid(b); // chao/walkable pode ser substituido
}

// Clicar num botao redondo da HUD nao pode minerar, construir nem disparar (ver ui_hud.h); a tecla de
// interagir, com um lugar da missao ao alcance, e' da missao.
bool using_tool(int player) {
    return (act_down(Act::Use, player) && !g_hud_pointer_over_button) ||
           (act_down(Act::UseKey, player) && !campaign::interact_in_reach());
}

// Um elemento por clique. No controle, o gatilho esquerdo mostra e o direito coloca, repetindo enquanto segurado;
// `armed`: apertado antes de mostrar, ele so' vale depois de solto.
static bool wants_to_place(bool showing, float dt) {
    constexpr float kRepeat = 0.25f;
    static bool held = false, armed = false;
    static float again = 0.0f;
    SESSION_STATE(held);
    SESSION_STATE(armed);
    SESSION_STATE(again);
    const bool pad = uses_pad(), before = held;
    held = act_down(pad ? Act::Use : Act::Place);
    if (!pad) return held && !before;
    armed = showing && held && (armed || !before);
    again = std::max(0.0f, again - dt);
    if (!armed || (before && again > 0.0f)) return false;
    again = kRepeat;
    return true;
}

static constexpr float kReach = 4.2f;       // alcance de interacao (minerar/colocar)

static bool overlaps_player(int tx, int tz) {
    return tile_max(tx) > g_player.pos.x - g_player.w * 0.5f && tile_min(tx) < g_player.pos.x + g_player.w * 0.5f &&
           tile_max(tz) > g_player.pos.y - g_player.h * 0.5f && tile_min(tz) < g_player.pos.y + g_player.h * 0.5f;
}

static float distance_to_tile(int tx, int tz) {
    const float dx = tile_center(tx) - g_player.pos.x;
    const float dz = tile_center(tz) - g_player.pos.y;
    return std::sqrt(dx * dx + dz * dz);
}

// ============= Mira sem cursor (docs/design/controle-e-cooperativo.md, 1.4) =============
static PadAim s_pad_aim;
SESSION_STATE(s_pad_aim);
const PadAim& pad_aim() { return s_pad_aim; }

static Block column_top(int tx, int tz) {
    const int stack = g_world->stack_height_at(tx, tz);
    if (stack > 0) return g_world->stack_block_at(tx, tz, stack - 1);
    const Block top = g_world->get(tx, tz);
    return top == Block::Air ? surface_block_at(*g_world, tx, tz) : top;
}

static int drop_in(int tx, int tz) {
    for (int i = 0; i < (int)g_drops.size(); ++i)
        if (world_to_tile(g_drops[(size_t)i].x) == tx && world_to_tile(g_drops[(size_t)i].z) == tz) return i;
    return -1;
}

// O que se procura ganha do chao comum: item caido, minerio e cristal, gelo, modulo.
static int worth(int tx, int tz) {
    if (drop_in(tx, tz) >= 0) return 4;
    switch (const Block b = column_top(tx, tz)) {
        case Block::Coal:
        case Block::Iron:
        case Block::Copper:
        case Block::Crystal:
        case Block::Metal: return 3;
        case Block::Ice: return 2;
        default: return is_module(b) ? 1 : 0;
    }
}

static std::string place_refusal() {
    if (g_inventory[(int)g_selected] <= 0) return std::string("Acabou: ") + ui::nome_do_elemento(g_selected) + ".";
    if (!g_has_place_target) return "Não cabe aqui.";
    if (overlaps_player(g_place_x, g_place_y)) return "Você está em cima.";
    if (g_world->stack_height_at(g_place_x, g_place_y) >= World::kMaxStackExtra) return "Não dá para empilhar mais.";
    return {};
}

// `seen` e' o ponto do mundo no centro da tela. Longe demais, vale a coluna logo 'a frente do jogador: minerar nunca
// falha por se olhar para o horizonte. Perto dele, o que tem valor puxa a mira; a camera nao se mexe.
static void aim_without_cursor(Vec2 seen, bool saw, float dt) {
    constexpr float kAhead = 3.0f, kPull = 0.35f, kSlide = 0.02f;
    const Vec2 body = g_player.pos;
    const auto away = [&](int tx, int tz) { return std::hypot(tile_center(tx) - body.x, tile_center(tz) - body.y); };
    if (!saw || away(world_to_tile(seen.x), world_to_tile(seen.y)) > kReach) {
        const float yaw = g_camera.yaw * (kPi / 180.0f);
        seen = {body.x - std::sin(yaw) * kAhead, body.y - std::cos(yaw) * kAhead};
    }
    int x = world_to_tile(seen.x), z = world_to_tile(seen.y);
    if (!g_world->in_bounds(x, z)) {
        s_pad_aim = {};
        return;
    }
    int best = worth(x, z);
    for (int tz = z - 1, cx = x, cz = z; tz <= cz + 1; ++tz)
        for (int tx = cx - 1; tx <= cx + 1; ++tx) {
            const float gap = std::hypot(std::max(0.0f, std::fabs(seen.x - tile_center(tx)) - 0.5f),
                                         std::max(0.0f, std::fabs(seen.y - tile_center(tz)) - 0.5f));
            if (gap > kPull || !g_world->in_bounds(tx, tz) || away(tx, tz) > kReach || worth(tx, tz) <= best) continue;
            best = worth(tx, tz);
            x = tx;
            z = tz;
        }

    const Block top = g_world->get(x, z);
    g_target_x = g_place_x = x;
    g_target_y = g_place_y = z;
    g_has_target = g_target_in_range = true;
    g_has_place_target = g_place_in_range = !is_base_structure(top) && !is_module(top);
    g_place_is_stack = g_has_place_target && !placeable_tile(top);
    g_target_drop = drop_in(x, z);

    PadAim& aim = s_pad_aim;
    const Vec2 to = g_target_drop >= 0 ? Vec2{g_drops[(size_t)g_target_drop].x, g_drops[(size_t)g_target_drop].z}
                                       : Vec2{tile_center(x), tile_center(z)};
    aim.x = aim.ring ? anim::approach_value(aim.x, to.x, kSlide, dt) : to.x;
    aim.z = aim.ring ? anim::approach_value(aim.z, to.y, kSlide, dt) : to.y;
    aim.ring = !act_down(Act::Run);
    aim.prize = g_target_drop >= 0 ? g_drops[(size_t)g_target_drop].item : best > 0 ? column_top(x, z) : Block::Air;
    aim.ghost = act_down(Act::Aim);
    aim.refusal = aim.ghost ? place_refusal() : "";
}

// ============= O que esta' sob a mira =============
struct AimRay {
    Vec3 origin, dir;
    float max;
};

// O que o raio viu no caminho: o ponto atingido e a ultima coluna em que caberia um bloco.
struct RayTrace {
    Vec2 seen{};
    bool saw = false;
    int place_x = -1, place_y = -1;
};

static void clear_targets() {
    g_has_target = g_target_in_range = g_has_place_target = g_place_in_range = g_place_is_stack = false;
    g_target_drop = -1;
}

// O drop tem "hitbox" um pouco generosa, e so' vale ao alcance do jogador.
static void aim_at_drop(const AimRay& ray) {
    float best_t = std::numeric_limits<float>::infinity();
    float best_perp2 = 0.0f;
    for (int i = 0; i < (int)g_drops.size(); ++i) {
        const ItemDrop& d = g_drops[(size_t)i];
        Vec3 c = {d.x, d.y, d.z};
        Vec3 rel = vec3_sub(c, ray.origin);
        float t = vec3_dot(rel, ray.dir);
        if (t < 0.2f || t > ray.max) continue;
        Vec3 closest = vec3_add(ray.origin, vec3_scale(ray.dir, t));
        Vec3 diff = vec3_sub(c, closest);
        float perp2 = vec3_dot(diff, diff);
        if (perp2 > 0.26f * 0.26f) continue;

        float dx = d.x - g_player.pos.x;
        float dz = d.z - g_player.pos.y;
        float d2 = dx * dx + dz * dz;
        if (d2 > (kReach + 1.5f) * (kReach + 1.5f)) continue;
        if (t < best_t || (std::fabs(t - best_t) < 0.15f && perp2 < best_perp2)) {
            best_t = t;
            best_perp2 = perp2;
            g_target_drop = i;
        }
    }
}

static void set_place_target(int tx, int tz, bool in_range) {
    g_place_x = tx;
    g_place_y = tz;
    g_has_place_target = true;
    g_place_in_range = in_range;
}

// Onde colocar para um alvo atingido: nele se for substituivel, em cima se ainda couber na pilha, ou no
// ultimo substituivel antes dele.
static void place_where_hit(int tx, int tz, Block top_b, const RayTrace& trace) {
    const bool top_stackable = !placeable_tile(top_b) && g_world->stack_height_at(tx, tz) < World::kMaxStackExtra;
    if (placeable_tile(top_b)) {
        set_place_target(tx, tz, g_target_in_range);
    } else if (top_stackable) {
        set_place_target(tx, tz, g_target_in_range);
        g_place_is_stack = true;
    } else if (trace.place_x != -1) {
        set_place_target(trace.place_x, trace.place_y, distance_to_tile(trace.place_x, trace.place_y) <= kReach);
    }
}

// Caminha pelo raio: em cada coluna nova testa a caixa do objeto; em cada ponto, o solo. O alvo e' a
// coluna do ponto atingido - na parede de um buraco, a metade de cima e' da coluna alta e a de baixo e'
// da funda.
static RayTrace trace_ray(const AimRay& ray) {
    RayTrace trace;
    int prev_tx = std::numeric_limits<int>::min();
    int prev_tz = std::numeric_limits<int>::min();
    for (float t = 0.20f; t <= ray.max; t += 0.05f) {
        Vec3 p = vec3_add(ray.origin, vec3_scale(ray.dir, t));
        int tx = world_to_tile(p.x);
        int tz = world_to_tile(p.z);
        if (!g_world->in_bounds(tx, tz)) break;

        Block top_b = g_world->get(tx, tz);
        const bool new_column = tx != prev_tx || tz != prev_tz;
        prev_tx = tx;
        prev_tz = tz;
        if (new_column && placeable_tile(top_b)) {
            trace.place_x = tx;
            trace.place_y = tz;
        }

        if (!inside_ground(*g_world, p, tx, tz) &&
            !(new_column && ray_hits_object(*g_world, ray.origin, ray.dir, ray.max, tx, tz))) continue;
        Block b = (top_b == Block::Air) ? surface_block_at(*g_world, tx, tz) : top_b;

        g_target_x = tx;
        g_target_y = tz;
        g_has_target = true;
        trace.seen = {p.x, p.z};
        trace.saw = true;
        g_target_in_range = (distance_to_tile(tx, tz) <= kReach);
        place_where_hit(tx, tz, top_b, trace);

        if (!g_onboarding.shown_first_mine && is_mineable(b)) {
            show_tip("{usar}", "Segure para minerar", g_onboarding.shown_first_mine);
        }
        break;
    }
    return trace;
}

static void target_column(int tx, int tz) {
    g_target_x = tx;
    g_target_y = tz;
    g_has_target = true;
    g_target_in_range = (distance_to_tile(tx, tz) <= kReach);
    set_place_target(tx, tz, g_target_in_range);
}

// Sem lugar direto para colocar: o vizinho substituivel do alvo mais perto do jogador.
static void place_beside_target() {
    float best_d2 = std::numeric_limits<float>::infinity();
    int best_x = -1;
    int best_y = -1;
    for (int oz = -1; oz <= 1; ++oz) {
        for (int ox = -1; ox <= 1; ++ox) {
            if (ox == 0 && oz == 0) continue;
            int tx = g_target_x + ox;
            int tz = g_target_y + oz;
            if (!g_world->in_bounds(tx, tz)) continue;
            Block nb = g_world->get(tx, tz);
            if (!placeable_tile(nb)) continue;
            float dx = tile_center(tx) - g_player.pos.x;
            float dz = tile_center(tz) - g_player.pos.y;
            float d2 = dx * dx + dz * dz;
            if (d2 < best_d2) {
                best_d2 = d2;
                best_x = tx;
                best_y = tz;
            }
        }
    }
    if (best_x != -1) set_place_target(best_x, best_y, best_d2 <= kReach * kReach);
}

static void find_targets(const AimRay& ray, float dt) {
    aim_at_drop(ray);
    const RayTrace trace = trace_ray(ray);
    // Sem hit: mantem a selecao no ultimo tile substituivel realmente visto.
    if (!g_has_target && trace.place_x != -1) target_column(trace.place_x, trace.place_y);
    if (!g_has_place_target && g_has_target) place_beside_target();

    if (uses_pad()) aim_without_cursor(trace.seen, trace.saw, dt);
    else s_pad_aim = {};
}

// ============= Minerar =============
struct MineTarget {
    bool aimed;         // ha' uma coluna mirada ao alcance
    int stack;          // blocos empilhados nela: minera-se sempre o topo primeiro
    Block block;
};

static MineTarget mine_target() {
    const bool aimed = g_has_target && g_target_in_range && g_world->in_bounds(g_target_x, g_target_y);
    const int stack = aimed ? g_world->stack_height_at(g_target_x, g_target_y) : 0;
    if (stack > 0) return {aimed, stack, g_world->stack_block_at(g_target_x, g_target_y, stack - 1)};
    Block block = aimed ? g_world->get(g_target_x, g_target_y) : Block::Air;
    if (aimed && block == Block::Air) block = surface_block_at(*g_world, g_target_x, g_target_y);
    return {aimed, stack, block};
}

static void warn_unbreakable_base(float dt) {
    static float base_warn_cd = 0.0f;
    SESSION_STATE(base_warn_cd);
    base_warn_cd -= dt;
    if (base_warn_cd <= 0.0f) {
        ui::avisar("Não dá para quebrar a base.", ui::TipoAviso::Aviso);
        base_warn_cd = 1.0f;
    }
}

static void reset_mining() {
    g_mine_progress = 0.0f;
    g_mine_block_x = -1;
    g_mine_block_y = -1;
    g_mine_hits = 0;
    g_mine_hit_timer = 0.0f;
}

static void face_target() {
    float dx = tile_center(g_target_x) - g_player.pos.x;
    float dz = tile_center(g_target_y) - g_player.pos.y;
    g_player.target_rotation = std::atan2(dx, dz) * (180.0f / kPi);
    if (g_player.target_rotation < 0.0f) g_player.target_rotation += 360.0f;
}

static float mine_hit_interval() {
    float stage = clamp01(g_terraform / 100.0f);
    float speed_mult = lerp(g_mining_cfg.early_game_speed_mult, g_mining_cfg.late_game_speed_mult, stage);
    speed_mult = std::max(0.25f, speed_mult);
    return std::max(g_mining_cfg.hit_interval_min, g_mining_cfg.hit_interval / speed_mult);
}

struct ChipStyle {
    float spread, speed_divisor, lift, life;
    int life_steps;
    float shade, glow, alpha;
};
static constexpr ChipStyle kHitChips{0.42f, 45.0f, 1.2f, 0.22f, 16, 0.85f, 0.15f, 0.95f};
static constexpr ChipStyle kWorkChips{0.4f, 50.0f, 1.0f, 0.3f, 20, 0.9f, 0.1f, 0.9f};

static void throw_chips(Block block, int count, const ChipStyle& style) {
    for (int i = 0; i < count; ++i) {
        Particle p;
        p.pos.x = tile_center(g_target_x) + (rand() % 100 - 50) / 100.0f * style.spread;
        p.pos.y = tile_center(g_target_y) + (rand() % 100 - 50) / 100.0f * style.spread;
        p.vel.x = (rand() % 100 - 50) / style.speed_divisor;
        p.vel.y = (rand() % 100 - 50) / style.speed_divisor - style.lift;
        p.life = style.life + (rand() % style.life_steps) / 100.0f;
        float br, bg, bb, ba;
        block_color(block, g_target_y, g_world->h, br, bg, bb, ba);
        p.r = br * style.shade + style.glow;
        p.g = bg * style.shade + style.glow;
        p.b = bb * style.shade + style.glow;
        p.a = style.alpha;
        g_particles.push_back(p);
    }
}

static void strike(Block block, int req_hits) {
    g_mine_hits = std::min(req_hits, g_mine_hits + 1);
    g_mine_progress = (float)g_mine_hits / (float)req_hits;

    g_player.mine_anim = std::max(g_player.mine_anim, g_player_visual_cfg.mine_impact_amp);
    rumble(Rumble::Dig);
    throw_chips(block, 4, kHitChips);
}

static void flood_around(void (*flood)(World&, int, int)) {
    const int nx4[4] = {1, -1, 0, 0}, nz4[4] = {0, 0, 1, -1};
    flood(*g_world, g_target_x, g_target_y);
    for (int k = 0; k < 4; ++k)
        flood(*g_world, g_target_x + nx4[k], g_target_y + nz4[k]);
}

// Lava se recolhe, nao se cava: baixar a coluna abriria um poco dentro do rio. A rocha fica na mesma
// cota e a lava em volta escorre de volta.
static void collect_lava() {
    g_world->set_ground(g_target_x, g_target_y, Block::Dirt);
    g_world->set(g_target_x, g_target_y, Block::Dirt);
    g_surface_dirty = true;
    float sy = terrain_grid_y(*g_world, 2 * g_target_x, 2 * g_target_y) + drop_spawn_y_for_block(Block::Lava);
    spawn_item_drop(Block::Lava, tile_center(g_target_x), tile_center(g_target_y), sy);
    flood_around(lava_flood_from);
    water_flood_from(*g_world, g_target_x, g_target_y);
}

// Rompimento de margem: a agua so' entra se `altura < nivel`, entao uma parede escavada ate' a cota
// exata da agua vizinha nao transbordaria e pareceria defeito. Nesse caso desce 1 unidade a mais.
static int breached_height(int height) {
    const int nb4[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    int brim = -32768;
    for (int k = 0; k < 4; ++k) {
        int tx = g_target_x + nb4[k][0], tz = g_target_y + nb4[k][1];
        if (!g_world->in_bounds(tx, tz)) continue;
        if (g_world->get_ground(tx, tz) != Block::Water) continue;
        int lvl = (int)g_world->height_at(tx, tz);
        if (lvl > brim) brim = lvl;
    }
    if (brim > -32768 && height >= brim) return std::max(0, brim - 1);
    return height;
}

// Tira 1 bloco inteiro de altura do terreno (convertido para unidades do heightmap).
static void dig_ground() {
    constexpr float kWorldBlockHeight = 1.0f;
    int dig_units = std::max(1, (int)std::lround(kWorldBlockHeight / std::max(0.01f, kHeightScale)));
    int16_t h = g_world->height_at(g_target_x, g_target_y);
    const int nh = breached_height(std::max(0, (int)h - dig_units));
    g_world->set_height(g_target_x, g_target_y, (int16_t)nh);

    // Mantem material de solo (ground-like) para permitir mineracao sequencial.
    Block prev_ground = g_world->get_ground(g_target_x, g_target_y);
    Block next_ground = Block::Dirt;
    if (prev_ground == Block::Sand) next_ground = Block::Sand;
    else if (prev_ground == Block::Snow || prev_ground == Block::Ice) next_ground = Block::Ice;
    g_world->set_ground(g_target_x, g_target_y, next_ground);
    g_world->set(g_target_x, g_target_y, next_ground);

    // Os 4 vizinhos tambem: o tile cavado podia ja' estar abaixo de uma agua que so' chegou depois.
    flood_around(water_flood_from);
    flood_around(lava_flood_from);
}

// So' o topo da pilha sai; o que estava embaixo aparece sozinho. Modulos nunca empilham.
static void pop_stack(Block b) {
    float spawn_y = terrain_support_y(*g_world, (float)g_target_x, (float)g_target_y);
    g_world->stack_pop(g_target_x, g_target_y);
    g_surface_dirty = true;
    Block drop = drop_item_for_block(b);
    spawn_item_drop(drop, tile_center(g_target_x), tile_center(g_target_y), spawn_y + drop_spawn_y_for_block(b));
}

static void remove_block(Block b) {
    if (b == Block::Lava) {
        collect_lava();         // ja' solta o proprio drop
    } else if (is_ground_like(b)) {
        dig_ground();
    } else {
        g_world->set(g_target_x, g_target_y, Block::Air);
    }

    g_surface_dirty = true;

    if (is_module(b)) {
        refund_cost(get_module_cost(b));
        g_modules.erase(std::remove_if(g_modules.begin(), g_modules.end(),
            [](const Module& m) { return m.x == g_target_x && m.y == g_target_y; }), g_modules.end());
    } else if (b != Block::Lava) {
        Block drop = drop_item_for_block(b);
        float sy = terrain_grid_y(*g_world, 2 * g_target_x, 2 * g_target_y) + drop_spawn_y_for_block(b);
        spawn_item_drop(drop, tile_center(g_target_x), tile_center(g_target_y), sy);
    }
}

static void break_block(const MineTarget& target) {
    spawn_block_particles(target.block, tile_center(g_target_x), tile_center(g_target_y), g_world->h);
    rumble(Rumble::Break);
    if (target.stack > 0) pop_stack(target.block);
    else remove_block(target.block);
}

// Um quadro segurando a ferramenta num bloco minerável.
static void dig_target(const MineTarget& target, float& particle_timer, float dt) {
    g_player.is_mining = true;
    g_player.mine_anim = std::max(g_player.mine_anim - dt * 7.5f, 0.0f);
    face_target();

    if (g_target_x != g_mine_block_x || g_target_y != g_mine_block_y) {
        reset_mining();
        g_mine_block_x = g_target_x;
        g_mine_block_y = g_target_y;
    }

    const int req_hits = std::max(1, block_hits_required(target.block));
    const float hit_interval = mine_hit_interval();
    g_mine_hit_timer -= dt;
    if (g_mine_hit_timer <= 0.0f) {
        g_mine_hit_timer = hit_interval;
        strike(target.block, req_hits);
    }

    particle_timer += dt;
    if (particle_timer >= 0.08f) {
        particle_timer = 0.0f;
        if (target.block != Block::Air) throw_chips(target.block, 2, kWorkChips);
    }

    if (g_mine_hits >= req_hits || g_mine_progress >= 0.999f) {
        break_block(target);
        reset_mining();
        particle_timer = 0.0f;
    }
}

// Segurar para minerar. Com o gatilho esquerdo apertado (`showing`), o direito coloca em vez de minerar.
static void update_mining(bool showing, float dt) {
    const bool mine_input = using_tool() && !showing;
    const MineTarget target = mine_target();
    if (mine_input && target.aimed && is_base_structure(target.block)) warn_unbreakable_base(dt);

    bool mine_ok = mine_input && target.aimed && is_mineable(target.block);
    if (mine_ok && is_ground_like(target.block)) {
        int16_t h = g_world->height_at(g_target_x, g_target_y);
        if (h <= 0) mine_ok = false; // bedrock local: evita mineracao infinita
    }
    static float mining_particle_timer = 0.0f;
    SESSION_STATE(mining_particle_timer);
    if (mine_ok) {
        dig_target(target, mining_particle_timer, dt);
    } else {
        g_player.is_mining = false;
        g_player.mine_anim = std::max(g_player.mine_anim - dt * 8.0f, 0.0f);
        mining_particle_timer = 0.0f;
        reset_mining();
    }
}

// ============= Colocar =============
static void spend_element(float cooldown) {
    g_inventory[(int)g_selected]--;
    g_surface_dirty = true;
    g_place_cd = cooldown;
}

static constexpr float kPlaceCooldown = 0.12f;

static void place_module(Block cur) {
    if (!is_unlocked(g_selected)) {
        ui::avisar("Módulo bloqueado. Colete mais recursos.", ui::TipoAviso::Aviso);
        return;
    }
    // O mesmo preco do menu de construcao; pela mao so' nao ha' fila.
    CraftCost cost = get_module_cost(g_selected);
    if (!can_afford(cost)) {
        ui::avisar("Faltam: " + ui::texto_falta(cost), ui::TipoAviso::Aviso);
        return;
    }
    spend_cost(cost);
    if (cur == Block::Water) g_world->set_ground(g_place_x, g_place_y, Block::Dirt);
    g_world->set(g_place_x, g_place_y, g_selected);
    g_modules.push_back(Module{g_place_x, g_place_y, g_selected, 0.0f});
    campaign::on_module_built(g_selected);
    g_surface_dirty = true;
    g_place_cd = 0.25f;

    if (g_selected == Block::CO2Factory) {
        ui::avisar("Fábrica de CO₂ ligada. Marte vai esquentar.");
    } else if (g_selected == Block::TerraformerBeacon) {
        ui::avisar("Terraformador ligado. Ele precisa da fase Degelo.");
    }
}

// Solo nao pode ir para o slot de objeto: get_block_height() da' altura zero a ground-like, e o bloco
// ficaria invisivel e sem colisao. Mais uma camada de terreno e' a pilha.
static void place_material(Block cur) {
    Block gr = g_world->get_ground(g_place_x, g_place_y);
    bool on_water = (cur == Block::Water || gr == Block::Water);
    if (is_ground_like(g_selected) && on_water) {
        // Aterrar agua troca o chao em vez de empilhar sobre o lago.
        g_world->set_ground(g_place_x, g_place_y, g_selected);
        if (cur == Block::Water) g_world->set(g_place_x, g_place_y, Block::Air);
        spend_element(kPlaceCooldown);
    } else if (is_ground_like(g_selected)) {
        // Debita so' se a pilha aceitou: kMaxStackExtra e' um teto real.
        if (g_world->stack_push(g_place_x, g_place_y, g_selected)) spend_element(kPlaceCooldown);
        else ui::avisar("Não dá para empilhar mais.", ui::TipoAviso::Aviso);
    } else {
        // O chao por baixo tambem deixa de ser agua, senao o jogador "nadaria" em cima do bloco.
        if (cur == Block::Water) g_world->set_ground(g_place_x, g_place_y, Block::Dirt);
        g_world->set(g_place_x, g_place_y, g_selected);
        spend_element(kPlaceCooldown);
    }
}

static void place_on_target() {
    const Block cur = g_world->get(g_place_x, g_place_y);
    if (placeable_tile_for_place(cur)) {
        if (overlaps_player(g_place_x, g_place_y)) return;
        if (is_module(g_selected)) place_module(cur);
        else if (g_inventory[(int)g_selected] > 0) place_material(cur);
    } else if (g_place_is_stack && !is_module(g_selected) && g_inventory[(int)g_selected] > 0) {
        if (!overlaps_player(g_place_x, g_place_y) && g_world->stack_push(g_place_x, g_place_y, g_selected))
            spend_element(kPlaceCooldown);
    }
}

static void update_placement(bool showing, float dt) {
    const bool place_input = wants_to_place(showing, dt), place_ready = g_place_cd <= 0.0f;
    if (place_input && !s_pad_aim.refusal.empty()) {
        rumble(Rumble::Denied);                 // o motivo esta' escrito ao lado do bloco
    } else if (place_input && g_has_place_target && g_place_in_range && g_place_cd <= 0.0f) {
        place_on_target();
    }
    if (place_ready && g_place_cd > 0.0f) {     // so' o que foi posto de verdade arma o intervalo
        const SoundFrom here((float)g_place_x, (float)g_place_y);
        play_world_sound(WorldSound::Build);
    }
}

static void update_particles(float dt) {
    for (auto& p : g_particles) {
        p.vel.y += 15.0f * dt;
        p.pos.x += p.vel.x * dt;
        p.pos.y += p.vel.y * dt;
        p.life -= dt;
    }
    g_particles.erase(std::remove_if(g_particles.begin(), g_particles.end(),
        [](const Particle& p) { return p.life <= 0.0f; }), g_particles.end());
}

void update_mining_and_placement(float dt) {
    // Ao volante nao ha' ferramenta nem mira; o que estiver no chao ainda e' recolhido.
    if (rover::driving()) {
        clear_targets();
        s_pad_aim = {};
        update_item_drops(dt);
        return;
    }

    // Atualizar camera antes do targeting, para a mira (+) do centro bater com o raycast.
    update_camera_for_frame();
    clear_targets();

    // A mira (+) segue o mouse (com controle, o centro da tela); o raycast parte da camera nessa direcao.
    const AimRay ray{g_camera.position, aim_ray(), std::clamp(g_camera.effective_distance + kReach + 3.0f, 8.0f, 55.0f)};

    // Com a arma na mao nao ha' alvo de bloco, mas os drops continuam sendo recolhidos.
    if (g_selected == Block::LaserPistol) {
        try_fire_laser_pistol(ray.origin, ray.dir, dt);
        s_pad_aim = {};
        update_item_drops(dt);
        return;
    }

    find_targets(ray, dt);
    if (g_place_cd > 0.0f) g_place_cd -= dt;

    const bool showing = uses_pad() && act_down(Act::Aim);
    update_mining(showing, dt);
    update_placement(showing, dt);

    update_item_drops(dt);
    update_particles(dt);
}
