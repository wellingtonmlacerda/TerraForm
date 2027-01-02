#include "player_physics.h"

#include "camera.h"       // reset_camera_near_player
#include "config_types.h" // PhysicsConfig, MiniMapRuntime (types of extern globals below)
#include "game_state.h"   // UnlockProgress
#include "ui/hud.h"
#include "noise.h"        // lerp
#include "world.h"        // World, g_world, surface_height_at, object_block_at, surface_block_at, get_block_height
#include "blocks.h"       // Block, is_solid, is_ground_like, TerraPhase, kBlockTypeCount
#include "modules_building.h"   // ConstructionJob, g_construction_queue, generate_base
#include "inventory_crafting.h" // g_inventory, g_selected
#include "campaign/colony.h"
#include "campaign/death.h"
#include "creatures.h"          // notify_player_respawned, reset_creature_state (novo jogo)
#include "minimap.h"            // reset_poi_discovery (novo jogo)
#include "interiors.h"          // interior_ceiling_at (o unico teto do jogo)
#include "rumble.h"
#include "session_state.h"
#include "terrain_surface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

// ConstructionJob/generate_base/g_construction_queue now come from modules_building.h
// (included above), and g_inventory/g_selected from inventory_crafting.h (also included
// above) - both real headers now that the items_particles/modules_building/
// inventory_crafting extraction stage exists. spawn_player_new_game (below) used to call
// a clear_construction_queue() wrapper defined in main.cpp, needed back when this file
// only had a forward declaration of the (then still main.cpp-owned) incomplete
// ConstructionJob type, for which std::vector<T>::clear() is not among the operations the
// standard guarantees to work with an incomplete T. Now that ConstructionJob is a
// complete type here (via modules_building.h), spawn_player_new_game calls
// g_construction_queue.clear() directly instead, and that wrapper is gone from main.cpp.
// Similarly, this file's own raw "extern std::array<int, kBlockTypeCount> g_inventory;"/
// "extern Block g_selected;" and "void generate_base(World& world);" forward declarations
// are gone too, replaced by the real declarations from the headers above.

// Globais de estado de jogo ainda definidas em main.cpp (dono continua sendo main.cpp
// ate as fases futuras de extracao: game_state para os recursos de base/jogador).
// Todas perderam o "static" que tinham em main.cpp porque spawn_player_new_game/
// respawn_player_at_base/spawn_player_at_base (abaixo) agora as leem/escrevem de outra
// unidade de traducao - mesmo padrao de g_oxygen/g_water_res em textures.cpp e
// g_terrain_cfg em world.cpp/config_io.cpp.
extern float g_base_energy;
extern float g_base_water;
extern float g_base_oxygen;
extern float g_base_food;
extern float g_base_integrity;
extern float g_player_oxygen;
extern float g_player_water;
extern float g_player_food;
extern float g_energy;   // Deprecated, use g_base_energy
extern float g_food;     // Deprecated, maps to g_player_food
extern UnlockProgress g_unlocks;
extern int g_base_x;
extern int g_base_y;
extern bool g_show_build_menu;
extern int g_build_menu_selection;
extern MiniMapRuntime g_minimap;

// Estas ja eram nao-static em main.cpp (extraidas/expostas em fases anteriores);
// so precisamos da declaracao aqui tambem, mesmo padrao de g_physics_cfg em camera.cpp.
extern float g_water_res;
extern float g_oxygen;
extern float g_terraform;
extern bool g_victory;
extern float g_temperature;
extern float g_co2_level;
extern float g_atmosphere;
extern TerraPhase g_phase;
extern PhysicsConfig g_physics_cfg;

// ============= Player =============
Player g_player;

// ============= Physics Runtime =============
PhysicsRuntime g_physics = {};
SESSION_STATE(g_player);
SESSION_STATE(g_physics);

Vec2 get_player_render_pos() { return g_physics.render_pos; }
float get_player_render_y() { return g_physics.render_pos_y; }

// g_player_visual_cfg (bob/breathing amplitudes) e' dono de main.cpp - mesmo padrao de
// extern local ja usado por building_interaction.cpp/creatures.cpp pra globais que nao tem
// header proprio ainda.
extern PlayerVisualConfig g_player_visual_cfg;

// get_weapon_muzzle_pos() mora em player_visual.cpp, junto da mao que segura a arma.

// ============= Movement / Collision =============
float approach(float cur, float target, float max_delta) {
    float d = target - cur;
    if (d > max_delta) return cur + max_delta;
    if (d < -max_delta) return cur - max_delta;
    return target;
}

// Parado, de pe, sobre o que houver neste ponto: solo, obstaculo ou superficie da agua.
void stand_player_at(const World& world, float x, float z) {
    g_player.pos = {x, z};
    g_player.vel = {0.0f, 0.0f};
    g_player.vel_y = 0.0f;
    g_player.pos_y = std::max(0.0f, terrain_rest_y(world, x, z));
    g_player.ground_height = g_player.pos_y;
    g_player.on_ground = true;
    g_player.can_jump = true;
}

void spawn_player_at_base() {
    // NA FRENTE da eclusa, no exterior - nao mais no tile central, que agora e' o meio do tambor
    // MACICO do domo (o exterior da base nao tem vao interno nenhum, ver interiors.h). Fonte unica
    // em modules_building.cpp pra spawn e geometria da base nao poderem discordar.
    int sx = g_base_x, sz = g_base_y;
    base_spawn_tile(sx, sz);
    if (g_world) stand_player_at(*g_world, (float)sx, (float)sz);
    g_player.facing_dir = 0;   // olhando pra eclusa (a base fica em -z a partir do spawn)
    g_player.rotation = 180.0f;
    g_player.target_rotation = 180.0f;
    g_player.w = g_physics_cfg.collider_width;
    g_player.h = g_physics_cfg.collider_depth;
    reset_camera_near_player(true);
    reset_player_physics_runtime(true);
}

// Teleporte generico pra coordenadas arbitrarias (as portas entre a base e os interiores).
void teleport_player_to(int x, int y) {
    if (g_world) stand_player_at(*g_world, (float)x, (float)y);
    reset_camera_near_player(true);
    reset_player_physics_runtime(true);
}

// Respawn automatico na base quando o jogador morre
void respawn_player_at_base(const char* death_reason) {
    spawn_player_at_base();
    
    // HP parcial apos respawn
    g_player.hp = 50;
    
    // Restaurar recursos parciais do traje
    g_player_oxygen = std::min(100.0f, g_player_oxygen + 50.0f);
    g_player_water = std::min(100.0f, g_player_water + 30.0f);
    g_player_food = std::min(100.0f, g_player_food + 20.0f);
    
    // Reabastecer jetpack
    g_player.jetpack_fuel = 50.0f;
    
    // Feedback visual
    ui::avisar(std::string("Resgatado na base: ") + death_reason + ".");
    
    // Pequena penalidade nos recursos da base
    g_base_energy = std::max(0.0f, g_base_energy - 10.0f);
    g_base_oxygen = std::max(0.0f, g_base_oxygen - 5.0f);

    // Respawn restaura so' 50 HP (nao 100) - uma criatura ja perseguindo bem na hora seria
    // injusta, entao concede alguns segundos de graca (creatures.cpp).
    notify_player_respawned();
}

void spawn_player_new_game(World& world) {
    // Precisa vir antes de generate_base(): colony::reset() esquece o que ja' foi construido, e
    // generate_base() ja marca o painel solar inicial como construido (campaign::on_module_built)
    // - se a ordem fosse invertida, esse reset apagaria a marcacao que acabou de ser feita.
    colony::reset();
    // Mesma razao de ordem que colony::reset(): as missoes de combate/exploracao leem estes
    // contadores, e generate_base() logo abaixo ja marca coisas como construidas.
    reset_creature_state();
    reset_poi_discovery();

    // Generate base first (sets g_base_x and g_base_y)
    generate_base(world);
    
    // Spawn at base
    spawn_player_at_base();
    
    g_player.hp = 100;

    // Starter kit - some resources to start building
    g_inventory.fill(0);
    g_inventory[(int)Block::Dirt] = 20;
    g_inventory[(int)Block::Stone] = 10;
    g_inventory[(int)Block::Iron] = 5;
    // Pistola de Laser ja fabricada de fabrica - pedido do jogador, ameaca leve/opcional
    // deve vir com o meio de lidar com ela desde o inicio, sem exigir fabricacao previa.
    g_inventory[(int)Block::LaserPistol] = 1;
    g_selected = Block::Dirt;
    
    // Player suit tanks - start full
    g_player_oxygen = 100.0f;
    g_player_water = 100.0f;
    g_player_food = 100.0f;
    
    // Base storage - start with some resources from the rocket
    g_base_energy = 100.0f;   // Reserva inicial do foguete - da tempo de construir o primeiro painel solar
    g_base_water = 30.0f;     // Small water reserve
    g_base_oxygen = 50.0f;    // Some O2 from the rocket
    g_base_food = 40.0f;      // Emergency rations
    g_base_integrity = 100.0f;  // Base starts in perfect condition
    
    // Clear construction queue
    g_construction_queue.clear();
    
    // Sync legacy variables
    g_energy = g_base_energy;
    g_water_res = g_player_water;
    g_oxygen = g_player_oxygen;
    g_food = g_player_food;
    
    // Reset terraforming state - frozen planet
    g_temperature = -60.0f;
    g_co2_level = 0.0f;
    g_atmosphere = 5.0f;  // Thin atmosphere
    g_terraform = 0.0f;
    g_phase = TerraPhase::Frozen;
    g_victory = false;
    
    // Progressive unlock system - only basic modules start unlocked
    g_unlocks = UnlockProgress{};
    g_unlocks.solar_unlocked = true;        // Começa com painel solar
    g_unlocks.water_extractor_unlocked = false;  // Desbloqueia ao coletar gelo
    g_unlocks.o2_generator_unlocked = false;     // Desbloqueia ao coletar ferro
    g_unlocks.greenhouse_unlocked = false;       // Desbloqueia ao ter agua
    g_unlocks.co2_factory_unlocked = false;      // Desbloqueia ao ter O2
    g_unlocks.habitat_unlocked = false;          // Desbloqueia ao ter estufa
    g_unlocks.terraformer_unlocked = false;      // Desbloqueia no final
    
    g_show_build_menu = false;
    g_build_menu_selection = 0;

    // Inicializar minimapa e fog of war
    size_t map_size = (size_t)world.w * (size_t)world.h;
    g_minimap.explored.clear();
    g_minimap.explored.resize(map_size, 0);  // Tudo inexplorado
    g_minimap.waypoints.clear();
    g_minimap.dirty_full = true;
    g_minimap.world_map_open = false;
    
    // (A revelacao inicial de um disco de raio 20 em volta da base saiu junto da nevoa: o mapa
    // agora mostra o mundo inteiro desde o inicio. Ver a nota em update_map_tick, minimap.cpp.)
}

// Colisao 3D - considera altura do jogador para permitir pular sobre blocos
struct TerrainPhysicsProfile {
    float speed_mult = 1.0f;
    float accel_mult = 1.0f;
    float decel_mult = 1.0f;
    float friction_mult = 1.0f;
    float slide_mult = 1.0f;
    const char* label = "Normal";
};

static TerrainPhysicsType terrain_type_from_block(Block b) {
    switch (b) {
        case Block::Ice:
            return TerrainPhysicsType::Ice;
        case Block::Water:
            return TerrainPhysicsType::Water;
        case Block::Sand:
            return TerrainPhysicsType::Sand;
        case Block::Stone:
        case Block::Coal:
        case Block::Iron:
        case Block::Copper:
        case Block::Crystal:
        case Block::Metal:
        case Block::Components:
            return TerrainPhysicsType::Stone;
        case Block::Organic:
            return TerrainPhysicsType::Mud;
        default:
            return TerrainPhysicsType::Normal;
    }
}

static TerrainPhysicsProfile terrain_profile_for(TerrainPhysicsType t, const PhysicsConfig& cfg) {
    TerrainPhysicsProfile p{};
    switch (t) {
        case TerrainPhysicsType::Ice:
            p.speed_mult = cfg.terrain_ice_speed;
            p.accel_mult = cfg.terrain_ice_accel;
            p.decel_mult = cfg.terrain_ice_decel;
            p.friction_mult = cfg.terrain_ice_friction;
            p.slide_mult = 1.45f;
            p.label = "Gelo";
            break;
        case TerrainPhysicsType::Sand:
            p.speed_mult = cfg.terrain_sand_speed;
            p.accel_mult = cfg.terrain_sand_accel;
            p.decel_mult = cfg.terrain_sand_accel;
            p.friction_mult = cfg.terrain_sand_friction;
            p.slide_mult = 0.90f;
            p.label = "Areia";
            break;
        case TerrainPhysicsType::Stone:
            p.speed_mult = cfg.terrain_stone_speed;
            p.accel_mult = cfg.terrain_stone_accel;
            p.decel_mult = cfg.terrain_stone_accel;
            p.friction_mult = cfg.terrain_stone_friction;
            p.slide_mult = 1.0f;
            p.label = "Pedra";
            break;
        case TerrainPhysicsType::Mud:
            p.speed_mult = cfg.terrain_mud_speed;
            p.accel_mult = cfg.terrain_mud_accel;
            p.decel_mult = cfg.terrain_mud_accel;
            p.friction_mult = cfg.terrain_mud_friction;
            p.slide_mult = 0.80f;
            p.label = "Lama";
            break;
        case TerrainPhysicsType::Water:
            p.speed_mult = cfg.terrain_water_speed;
            p.accel_mult = cfg.terrain_water_accel;
            p.decel_mult = cfg.terrain_water_accel;
            p.friction_mult = cfg.terrain_water_friction;
            p.slide_mult = 0.70f;
            p.label = "Água";
            break;
        default:
            p.speed_mult = 1.0f;
            p.accel_mult = 1.0f;
            p.decel_mult = 1.0f;
            p.friction_mult = 1.0f;
            p.slide_mult = 1.0f;
            p.label = "Normal";
            break;
    }
    return p;
}

// ============= Chao sob o jogador =============
// O jogador e' um PE (o centro do corpo) que anda sobre terrain_surface_y(), mais uma caixa que colide
// com o que estiver EM CIMA do solo: objeto, modulo, pilha. Relevo nao e' parede nem degrau - quem
// decide se ele deixa passar e' a inclinacao:
//   ate' slope_limit_normal_y (~48 graus)   anda, com o pe colado no chao na subida e na descida
//   barranco curto, ate' step_height        escala andando, mais devagar
//   acima disso                             nao sobe, e quem esta' em cima escorrega
//   obstaculo                               bloqueia sempre; so' pulando

// Obstaculo com o topo ate' aqui acima do pe nao segura o jogador: ele passa a pisar em cima.
constexpr float kStepOver = 0.08f;

struct GroundContact {
    float height = 0.0f;                 // apoio: o solo, ou o topo do obstaculo em que o jogador pisa
    Block surface = Block::Dirt;
    Vec3 normal = {0.0f, 1.0f, 0.0f};    // media em volta do pe: a de uma face so' oscila a cada passo
    Vec3 face = {0.0f, 1.0f, 0.0f};      // a da face exata sob o pe
    Vec2 downhill = {0.0f, 0.0f};
    float slope = 0.0f;                  // metros de descida por metro andado, na face sob o pe
    bool steep = false;                  // nao da' para ficar de pe aqui
};

static float max_walk_slope(const PhysicsConfig& cfg) {
    const float y = cfg.slope_limit_normal_y;
    return std::sqrt(1.0f - y * y) / y;
}

static float soil_at(const World& world, Vec2 point) { return terrain_surface_y(world, point.x, point.y); }

static Vec2 uphill_at(const World& world, Vec2 point) {
    const Vec3 normal = terrain_surface_normal(world, point.x, point.y);
    return vec2_normalize({-normal.x, -normal.z});
}

static bool obstacle_top(const World& world, int tx, int tz, float& out_top) {
    const float above_soil = get_block_height(object_block_at(world, tx, tz)) + (float)world.stack_height_at(tx, tz);
    if (above_soil <= 0.0f) return false;
    out_top = terrain_grid_y(world, 2 * tx, 2 * tz) + above_soil;
    return true;
}

static bool obstacle_blocks(const World& world, int tx, int tz, float above_y) {
    if (!world.in_bounds(tx, tz)) return true;
    float top = 0.0f;
    return obstacle_top(world, tx, tz, top) && top > above_y;
}

// O obstaculo apoia sob qualquer parte da base do corpo: e' o que deixa ficar na beirada de um bloco.
static float support_height(const World& world, const Player& p, float highest_top, Block* out_surface = nullptr) {
    float height = soil_at(world, p.pos);
    Block surface = surface_block_at(world, world_to_tile(p.pos.x), world_to_tile(p.pos.y));
    const float hw = p.w * 0.475f, hd = p.h * 0.475f;
    for (const Vec2& corner : {Vec2{0.0f, 0.0f}, Vec2{-hw, -hd}, Vec2{hw, -hd}, Vec2{-hw, hd}, Vec2{hw, hd}}) {
        const int tx = world_to_tile(p.pos.x + corner.x), tz = world_to_tile(p.pos.y + corner.y);
        float top = 0.0f;
        if (!obstacle_top(world, tx, tz, top) || top > highest_top || top <= height) continue;
        height = top;
        surface = stack_top_block_at(world, tx, tz);
    }
    if (out_surface) *out_surface = surface;
    return height;
}

static GroundContact probe_ground(const World& world, const PhysicsConfig& cfg, const Player& p, float highest_top) {
    GroundContact ground;
    const float soil = soil_at(world, p.pos);
    ground.height = support_height(world, p, highest_top, &ground.surface);
    if (ground.height > soil) return ground;   // em cima de bloco: plano

    constexpr float kFoot = 0.28f;
    const Vec2 around[4] = {{kFoot, 0.0f}, {-kFoot, 0.0f}, {0.0f, kFoot}, {0.0f, -kFoot}};
    float heights[4];
    for (int i = 0; i < 4; ++i) {
        const Vec2 point = vec2_add(p.pos, around[i]);
        heights[i] = soil_at(world, point);
        g_physics.debug_rays[(size_t)i] = {{point.x, p.pos_y + 0.5f, point.y}, {point.x, heights[i], point.y}, true};
    }
    g_physics.debug_ray_count = 4;
    ground.normal = vec3_normalize({heights[1] - heights[0], 2.0f * kFoot, heights[3] - heights[2]});

    ground.face = terrain_surface_normal(world, p.pos.x, p.pos.y);
    const float run = std::hypot(ground.face.x, ground.face.z);
    if (run < 1e-4f) return ground;
    ground.slope = run / ground.face.y;
    ground.downhill = {ground.face.x / run, ground.face.z / run};

    // Face ingreme so' derruba quando o solo continua descendo. No fundo de uma vala ou de um buraco
    // estreito tudo em volta e' parede, e ali o jogador esta' de pe, podendo pular.
    constexpr float kSlideProbe = 0.40f;
    const float limit = max_walk_slope(cfg);
    ground.steep = ground.slope > limit &&
                   soil - soil_at(world, vec2_add(p.pos, vec2_scale(ground.downhill, kSlideProbe))) > limit * kSlideProbe;
    return ground;
}

// ============= Atravessar o relevo =============

// Barranco curto: depois do trecho ingreme ha' chao firme, a no maximo step_height de onde a subida
// comecou? `on_face` = o ponto de partida ja' e' a parede do barranco.
static bool reaches_ledge(const World& world, const PhysicsConfig& cfg, Vec2 from, Vec2 direction,
                          float climb_base, bool on_face) {
    constexpr float kStride = 0.15f;
    constexpr int kStrides = 12;   // o barranco mais inclinado que ainda se anda ocupa 1,8 m para subir 2
    const float walkable_rise = max_walk_slope(cfg) * kStride;
    bool climbing = on_face;
    float previous = soil_at(world, from);
    for (int i = 1; i <= kStrides; ++i) {
        const float height = soil_at(world, vec2_add(from, vec2_scale(direction, kStride * (float)i)));
        if (height > climb_base + cfg.step_height + cfg.collision_skin) return false;
        if (height - previous > walkable_rise) climbing = true;
        else if (climbing) return true;
        previous = height;
    }
    return false;
}

struct Stride {
    bool allowed = false;
    float pace = 1.0f;               // fracao do passo que cabe neste quadro ao escalar
    Vec2 blocked_by = {0.0f, 0.0f};  // direcao da subida que barrou
};

static Stride try_stride(const World& world, const PhysicsConfig& cfg, const Player& p, Vec2 delta, bool may_climb) {
    const float distance = vec2_length(delta);
    const Vec2 direction = vec2_scale(delta, 1.0f / distance);
    const Vec2 to = vec2_add(p.pos, delta);
    const float soil = soil_at(world, to);
    const float walkable_rise = max_walk_slope(cfg) * distance;
    const float rise = soil - p.pos_y;
    constexpr float kRounding = 0.0005f;   // folga maior que isso deixa subir paredao aos milimetros
    if (rise > walkable_rise + kRounding) {
        if (may_climb && reaches_ledge(world, cfg, p.pos, direction, g_physics.climb_base_y, true)) {
            g_physics.stepped = true;
            return {true, std::max(0.15f, walkable_rise / rise)};
        }
        return {false, 1.0f, uphill_at(world, to)};
    }

    // O corpo tem largura: diante de um paredao ele para com o ombro, nao com o centro. So' conta o que
    // passa da cintura E que este passo aproxima - numa vala estreita os dois lados ja' encostam, e
    // andar ao longo dela tem que continuar livre.
    constexpr float kWaist = 0.90f, kDiagonal = 0.7071f;
    const Vec2 side = {-direction.y, direction.x};
    const float foot = std::max(p.pos_y, soil);
    for (const Vec2& toward : {direction, vec2_scale(vec2_add(direction, side), kDiagonal),
                               vec2_scale(vec2_sub(direction, side), kDiagonal)}) {
        const Vec2 shoulder = vec2_scale(toward, p.w * 0.5f);
        const float wall = soil_at(world, vec2_add(to, shoulder)) - foot;
        if (wall <= kWaist) continue;
        const float wall_before = soil_at(world, vec2_add(p.pos, shoulder)) - p.pos_y;
        if (wall <= wall_before + walkable_rise) continue;   // rente a' parede, so' o chao a' frente sobe
        if (may_climb && reaches_ledge(world, cfg, p.pos, direction, g_physics.climb_base_y, false)) break;
        return {false, 1.0f, uphill_at(world, vec2_add(to, shoulder))};
    }
    return {true};
}

// O passo que o relevo permite: o pedido, senao o que desliza ao longo da parede, senao um eixo so'.
static Vec2 stride_over_terrain(Player& p, const World& world, const PhysicsConfig& cfg, Vec2 delta, bool may_climb) {
    if (vec2_length(delta) < 1e-6f) return delta;
    const Stride wanted = try_stride(world, cfg, p, delta, may_climb);
    if (wanted.allowed) return vec2_scale(delta, wanted.pace);

    const Vec2 wall = wanted.blocked_by;
    (std::fabs(wall.x) > std::fabs(wall.y) ? g_physics.hit_x : g_physics.hit_z) = true;
    g_physics.collision_normal = vec2_scale(wall, -1.0f);
    const auto without_wall = [&](Vec2 v) { return vec2_sub(v, vec2_scale(wall, std::max(0.0f, vec2_dot(v, wall)))); };
    p.vel = without_wall(p.vel);

    for (const Vec2& option : {without_wall(delta), Vec2{delta.x, 0.0f}, Vec2{0.0f, delta.y}}) {
        if (vec2_length(option) < 1e-6f) continue;
        const Stride stride = try_stride(world, cfg, p, option, may_climb);
        if (stride.allowed) return vec2_scale(option, stride.pace);
    }
    p.vel = {0.0f, 0.0f};
    return {0.0f, 0.0f};
}

// A altura muda de uma vez (aterro, buraco que encheu, descer de um bloco baixo). A fisica muda na hora,
// porque o passo seguinte colide com ela; o desenho acompanha aos poucos (ver step_visual_offset).
static void lift_player(Player& p, const PhysicsConfig& cfg, float rise) {
    p.pos_y += rise;
    g_physics.prev_pos_y += rise;
    g_physics.step_visual_offset = std::clamp(g_physics.step_visual_offset + rise, -cfg.step_height, cfg.step_height);
}

// Cola o pe no solo depois de um passo. Sem isto toda descida vira uma sequencia de microquedas
// ("microquedas constantes em terreno irregular", relato do jogador). Quem anda para fora de um
// paredao perde o chao e cai de verdade.
static void follow_ground(Player& p, const World& world, const PhysicsConfig& cfg, Vec2 moved, float slope_under_foot,
                          bool& attached) {
    const float support = support_height(world, p, attached ? p.pos_y + kStepOver : p.pos_y);
    const float drop = p.pos_y - support;
    if (drop > 0.0f && !attached) return;
    if (drop > 0.0f) {
        const float distance = vec2_length(moved);
        const float steepest = std::max(max_walk_slope(cfg), slope_under_foot * 1.3f);
        attached = drop <= steepest * distance + cfg.ground_tolerance;
        if (!attached && distance > 1e-6f) {   // degrau curto: o solo meio metro adiante ainda esta' ao alcance
            const Vec2 ahead = vec2_add(p.pos, vec2_scale(moved, 0.5f / distance));
            attached = p.pos_y - soil_at(world, ahead) <= cfg.step_down_snap;
            if (attached) lift_player(p, cfg, -drop);
        }
        if (!attached) return;
    }
    p.pos_y = support;
}

// ============= Atravessar obstaculos =============

// Para na face do primeiro obstaculo que a caixa do corpo alcancou neste eixo.
static void resolve_axis_collision(Player& p, const World& world, const PhysicsConfig& cfg, float move, bool axis_x) {
    if (move == 0.0f) return;
    const float skin = cfg.collision_skin;
    float& along = axis_x ? p.pos.x : p.pos.y;
    const float across = axis_x ? p.pos.y : p.pos.x;
    const float half = (axis_x ? p.w : p.h) * 0.5f;
    const float half_across = (axis_x ? p.h : p.w) * 0.5f - skin;

    const int front = world_to_tile(along + (move > 0.0f ? half : -half));
    for (int side = world_to_tile(across - half_across); side <= world_to_tile(across + half_across); ++side) {
        const int tx = axis_x ? front : side, tz = axis_x ? side : front;
        if (!obstacle_blocks(world, tx, tz, p.pos_y + skin + kStepOver)) continue;
        along = move > 0.0f ? tile_min(front) - half - skin : tile_max(front) + half + skin;
        (axis_x ? p.vel.x : p.vel.y) = 0.0f;
        (axis_x ? g_physics.hit_x : g_physics.hit_z) = true;
        const float away = move > 0.0f ? -1.0f : 1.0f;
        g_physics.collision_normal = axis_x ? Vec2{away, 0.0f} : Vec2{0.0f, away};
        return;
    }
}

// Corrige pequenas penetracoes residuais em paredes (drift/jitter acumulado).
static void depenetrate_player_horizontal(Player& p, const World& world, const PhysicsConfig& cfg) {
    const float skin = cfg.collision_skin;
    for (int iter = 0; iter < 5; ++iter) {
        // Mesma folga de resolve_axis_collision: num topo que passa por cima, o jogador sobe.
        float foot_y = p.pos_y + skin + kStepOver;

        float left = p.pos.x - p.w * 0.5f + skin;
        float right = p.pos.x + p.w * 0.5f - skin;
        float front = p.pos.y - p.h * 0.5f + skin;
        float back = p.pos.y + p.h * 0.5f - skin;

        int x0 = world_to_tile(left) - 1;
        int x1 = world_to_tile(right) + 1;
        int z0 = world_to_tile(front) - 1;
        int z1 = world_to_tile(back) + 1;

        bool has_overlap = false;
        float best_push = 0.0f;
        bool best_axis_x = true;
        float best_abs = std::numeric_limits<float>::infinity();

        for (int tz = z0; tz <= z1; ++tz) {
            for (int tx = x0; tx <= x1; ++tx) {
                if (!obstacle_blocks(world, tx, tz, foot_y)) continue;

                float tile_l = tile_min(tx);
                float tile_r = tile_max(tx);
                float tile_f = tile_min(tz);
                float tile_b = tile_max(tz);

                float overlap_x = std::min(right, tile_r) - std::max(left, tile_l);
                float overlap_z = std::min(back, tile_b) - std::max(front, tile_f);
                if (overlap_x <= 0.0f || overlap_z <= 0.0f) continue;
                has_overlap = true;

                float push_x_neg = (tile_l - right) - skin;
                float push_x_pos = (tile_r - left) + skin;
                float push_z_neg = (tile_f - back) - skin;
                float push_z_pos = (tile_b - front) + skin;

                float cand_x = (std::fabs(push_x_neg) < std::fabs(push_x_pos)) ? push_x_neg : push_x_pos;
                float cand_z = (std::fabs(push_z_neg) < std::fabs(push_z_pos)) ? push_z_neg : push_z_pos;

                float abs_x = std::fabs(cand_x);
                float abs_z = std::fabs(cand_z);
                if (abs_x < best_abs) {
                    best_abs = abs_x;
                    best_push = cand_x;
                    best_axis_x = true;
                }
                if (abs_z < best_abs) {
                    best_abs = abs_z;
                    best_push = cand_z;
                    best_axis_x = false;
                }
            }
        }

        if (!has_overlap || !std::isfinite(best_abs) || best_abs <= 1e-6f) break;
        best_push = std::clamp(best_push, -0.35f, 0.35f);
        if (best_axis_x) {
            p.pos.x += best_push;
            p.vel.x = 0.0f;
            g_physics.hit_x = true;
        } else {
            p.pos.y += best_push;
            p.vel.y = 0.0f;
            g_physics.hit_z = true;
        }
    }
}

// REMOVIDO: a barreira analitica da cupula (apply_dome_barrier / s_dome_barrier_inside /
// set_dome_barrier_side) e, junto com ela, o teleporte de porta que só existia por causa dela
// (era em main.cpp).
//
// Motivo (bug reportado pelo jogador): a colisao da base era um CILINDRO INVISIVEL calculado por
// matematica, e a passagem pro corredor da estufa era um buraco invisivel nesse cilindro - ou seja,
// o jogador atravessava a casca visivel do domo sem ver porta nenhuma ("esta sem porta para acessar
// a estufa, estou passando direto pela parede"). Uma regra de colisao que nao corresponde a nada
// desenhado e' indefensavel: qualquer vao nela vira "parede invisivel".
//
// Agora as paredes da base sao BLOCOS de verdade (RocketHull/DomeGlass empilhados, ver
// generate_base) com VAOS reais nos corredores e escotilha desenhada em volta de cada vao - a
// colisao e a porta passaram a ser a mesma coisa que o jogador ve. Nada fora deste arquivo lia o
// lado da barreira, entao a remocao e' local.
//
// Efeito colateral aceito e deliberado: uma parede de 3 blocos (3.0 de mundo) da pra sobrevoar com
// jetpack (o apice do pulo e' jump_velocity^2/(2*gravity) = 1.367, entao a pe nao passa). O
// cilindro de altura infinita existia pra fechar isso, mas parede invisivel foi exatamente o que o
// jogador rejeitou - a base e' um abrigo, nao uma prisao.
//
// kDomeWallRadius CONTINUA existindo: e' usado como numero puro pela exclusao do scanner de POI
// (minimap.cpp) e pelo raio do piso/anel do hub.

static void move_player_horizontal(Player& p, const World& world, const PhysicsConfig& cfg, const Vec2& world_delta,
                                   bool may_climb, float slope_under_foot, bool& attached) {
    float max_component = std::max(std::fabs(world_delta.x), std::fabs(world_delta.y));
    int substeps = std::max(1, (int)std::ceil(max_component / std::max(0.05f, cfg.max_move_per_substep)));
    Vec2 step_delta = vec2_scale(world_delta, 1.0f / (float)substeps);

    for (int i = 0; i < substeps; ++i) {
        const Vec2 from = p.pos;
        const Vec2 stride = stride_over_terrain(p, world, cfg, step_delta, may_climb);
        p.pos.x += stride.x;
        resolve_axis_collision(p, world, cfg, stride.x, true);
        p.pos.y += stride.y;
        resolve_axis_collision(p, world, cfg, stride.y, false);
        if (i == substeps - 1) depenetrate_player_horizontal(p, world, cfg);

        p.pos.x = std::clamp(p.pos.x, 0.5f, (float)world.w - 1.5f);
        p.pos.y = std::clamp(p.pos.y, 0.5f, (float)world.h - 1.5f);
        follow_ground(p, world, cfg, vec2_sub(p.pos, from), slope_under_foot, attached);
    }
}

// Empurra quem esta' num solo inclinado demais. O comando so' desvia para os lados: subir de volta nao
// da', e descer ja' vem de graca.
static void slide_down(Player& p, const PhysicsConfig& cfg, const GroundContact& ground, Vec2 steer,
                       float slide_mult, float dt) {
    constexpr float kMaxSlideSpeed = 9.0f;   // ao longo da encosta
    const Vec2 side = {-ground.downhill.y, ground.downhill.x};
    const float steepness = clamp01((cfg.slope_limit_normal_y - ground.face.y) / cfg.slope_limit_normal_y);

    float down = vec2_dot(p.vel, ground.downhill);
    if (down < 0.0f) down = approach(down, 0.0f, cfg.ground_deceleration * dt);   // subia no embalo
    down += cfg.slope_slide_accel * slide_mult * lerp(0.35f, 1.0f, steepness) * dt;
    down = std::min(down, kMaxSlideSpeed * ground.face.y);
    const float across = approach(vec2_dot(p.vel, side), vec2_dot(steer, side) * cfg.max_speed * 0.5f,
                                  cfg.air_acceleration * dt);
    p.vel = vec2_add(vec2_scale(ground.downhill, down), vec2_scale(side, across));
}

static float slope_speed_multiplier(const Vec3& normal, const Vec2& move_dir, const PhysicsConfig& cfg) {
    if (vec2_length(move_dir) < 1e-5f) return 1.0f;

    Vec2 uphill = vec2_normalize({-normal.x, -normal.z});
    if (vec2_length(uphill) < 1e-5f) return 1.0f;

    float along_uphill = vec2_dot(move_dir, uphill);
    float steepness = clamp01(1.0f - normal.y);
    if (along_uphill > 0.0f) {
        return lerp(1.0f, cfg.slope_uphill_speed_mult, steepness * along_uphill);
    }
    if (along_uphill < 0.0f) {
        return lerp(1.0f, cfg.slope_downhill_speed_mult, steepness * (-along_uphill));
    }
    return 1.0f;
}

// ============= Agua =============
// O jogador pisa no leito enquanto da' pe (vau) e boia quando a agua passa disso (nado). "O chao
// embaixo e' agua" nao e' "estou na agua": as duas coisas dependem da ALTURA do pe em relacao a
// superficie. Confundir as duas foi o defeito "quando tento voar sobre a agua ele do nada aparece
// dentro dela".

// Dois limites para o nado nao ligar e desligar em cima da linha. O de entrada e' o quanto o corpo
// afunda ao nadar (o desenho do jogador e a ponta da arma descontam a mesma medida): trocar de um estado
// para o outro nao muda a altura do corpo na tela.
constexpr float kSwimDepth = 0.60f;
constexpr float kWadeDepth = 0.50f;

struct WaterHere {
    bool present = false;
    float level = 0.0f;
    float depth = 0.0f;
};

static WaterHere water_at(const World& world, const Player& p) {
    WaterHere water;
    water.present = terrain_water_level(world, p.pos.x, p.pos.y, water.level);
    if (water.present) water.depth = water.level - soil_at(world, p.pos);
    return water;
}

static void update_swimming(Player& p, const WaterHere& water) {
    const auto place_at = [&](float height) {
        g_physics.prev_pos_y += height - p.pos_y;
        p.pos_y = height;
    };
    const bool was_swimming = g_physics.in_water;
    if (!water.present) {
        g_physics.in_water = false;
    } else if (was_swimming) {
        g_physics.in_water = water.depth > kWadeDepth && p.pos_y <= water.level + 0.06f;
        if (water.depth <= kWadeDepth && p.pos_y <= water.level + 0.06f) place_at(water.level - water.depth);
    } else if (water.depth > kSwimDepth && p.pos_y <= water.level + 0.02f && p.vel_y <= 0.0f) {
        g_physics.in_water = true;
        if (p.on_ground) place_at(water.level);
        constexpr float kSplashSpeed = 2.5f;   // a agua engole a queda, seja de que altura for
        p.vel_y = std::max(p.vel_y, -kSplashSpeed);
    }
}

// Sobe e desce dentro da agua, entre o leito e a superficie. Com a mochila o teto nao vale: e' assim
// que se decola do meio de um lago.
static void float_in_water(Player& p, const World& world, float dt) {
    const float before = p.pos_y;
    p.pos_y += p.vel_y * dt;

    const float bed = support_height(world, p, before + kStepOver);
    p.on_ground = p.pos_y <= bed;
    if (p.on_ground) {
        p.pos_y = bed;
        p.vel_y = std::max(0.0f, p.vel_y);
    }
    const WaterHere water = water_at(world, p);
    if (water.present && !g_physics.water_exit_thrust && p.pos_y > water.level) {
        p.pos_y = water.level;
        p.vel_y = std::min(0.0f, p.vel_y);
    }
    g_physics.submerged = water.present && p.pos_y + g_physics_cfg.collider_height < water.level;
}

// MARGEM ALTA. Quem esta' na agua, segura o pulo e empurra contra um barranco ou parede que nao se sobe
// andando escala ate' o topo. E' o que faz toda margem ter saida, mesmo com a mochila vazia ("cai na
// agua e nao consigo sair", relato do jogador).
static void update_bank_climb(const Player& p, const World& world, const PhysicsConfig& cfg,
                              const PlayerPhysicsInput& input, Vec2 move_dir) {
    const bool pushing = input.has_move && input.jump_held;
    if (g_physics.bank_climbing) {
        g_physics.bank_climbing = pushing && p.pos_y < g_physics.bank_climb_top;
        return;
    }
    if (!pushing) return;

    // Encostado no barranco o pe ja' esta' um palmo fora da agua: vale a que ficou logo atras.
    float level = 0.0f;
    const Vec2 behind = vec2_sub(p.pos, vec2_scale(move_dir, 0.6f));
    if (!terrain_water_level(world, p.pos.x, p.pos.y, level) && !terrain_water_level(world, behind.x, behind.y, level)) return;
    if (p.pos_y > level + 0.3f) return;

    // O barranco tem que comecar ao alcance do braco; o topo dele pode estar mais adiante.
    constexpr float kArmReach = 1.6f, kStride = 0.2f;
    const float walkable_rise = max_walk_slope(cfg) * kStride;
    float top = level, previous = level;
    bool on_wall = false;
    for (float ahead = kStride; on_wall || ahead <= kArmReach; ahead += kStride) {
        const Vec2 point = vec2_add(p.pos, vec2_scale(move_dir, ahead));
        const float height = std::max(level, terrain_support_y(world, point.x, point.y));
        if (height - previous > walkable_rise) on_wall = true;
        else if (on_wall) break;
        top = std::max(top, height);
        previous = height;
    }
    if (top <= level + cfg.step_height) return;   // sai andando
    g_physics.bank_climbing = true;
    g_physics.bank_climb_top = top + 0.05f;
}

// Queda: desce o que a velocidade manda e pousa. Devolve falso se o jogador morreu do tombo.
static bool fall_and_land(Player& p, const World& world, const PhysicsConfig& cfg, float dt) {
    const float before = p.pos_y;
    p.pos_y += p.vel_y * dt;
    const GroundContact ground = probe_ground(world, cfg, p, std::max(before, p.pos_y) + kStepOver);
    p.ground_height = ground.height;
    if (p.pos_y > ground.height) return true;

    p.pos_y = ground.height;
    const Vec3 velocity = {p.vel.x, p.vel_y, p.vel.y};
    const float impact_speed = -vec3_dot(velocity, ground.face);
    if (impact_speed < 0.0f) return true;   // subindo rente a' encosta: ainda e' voo
    constexpr float kSoft = 6.0f, kHard = 20.0f;        // m/s: descer um degrau nao se sente
    rumble(Rumble::Land, (impact_speed - kSoft) / (kHard - kSoft));

    // Pousar na agua (rio/lago/mar) nunca doi.
    if (impact_speed > cfg.fall_damage_min_speed && !water_at(world, p).present) {
        const float dmg = std::clamp((impact_speed - cfg.fall_damage_min_speed) * cfg.fall_damage_per_unit,
                                     0.0f, cfg.fall_damage_max);
        p.hp = std::max(0, p.hp - (int)std::lround(dmg));
        if (p.hp <= 0) {
            player_died(DeathCause::Fall);
            return false;
        }
    }
    if (ground.steep) {   // a encosta desvia a queda morro abaixo em vez de para-la
        const Vec3 along = vec3_add(velocity, vec3_scale(ground.face, impact_speed));
        p.vel = {along.x, along.z};
    }
    p.vel_y = 0.0f;
    p.on_ground = true;
    return true;
}

// Avisa a camera, o controle e o desenho. A intensidade vai da queda que mal feriria ate' a velocidade terminal.
static void raise_landing_dust(const Player& p, const PhysicsConfig& cfg, float ground_y, float speed) {
    constexpr float kSeconds = 1.1f, kFaintest = 0.25f;
    g_physics.landing_dust_timer = kSeconds;
    g_physics.landing_dust_pos = {p.pos.x, ground_y, p.pos.y};
    g_physics.landing_dust_intensity = std::clamp((speed - cfg.fall_damage_min_speed) / (cfg.terminal_velocity - cfg.fall_damage_min_speed), kFaintest, 1.0f);
}

// Onde o jogador esta' apoiado neste passo, antes de mover.
struct Footing {
    GroundContact ground;
    WaterHere water;
    bool in_water, climbing, sliding;
};

static void begin_step(Player& p, const World& world, const PhysicsConfig& cfg) {
    p.w = cfg.collider_width;
    p.h = cfg.collider_depth;

    g_physics.stepped = false;
    g_physics.hit_x = false;
    g_physics.hit_z = false;
    g_physics.sliding = false;
    g_physics.submerged = false;
    g_physics.collision_normal = {0.0f, 0.0f};

    const float buried = soil_at(world, p.pos) - p.pos_y;
    if (buried > 0.0f) lift_player(p, cfg, buried);
}

static Footing find_footing(Player& p, const World& world, const PhysicsConfig& cfg, const PlayerPhysicsInput& input, Vec2 move_dir) {
    const GroundContact ground = probe_ground(world, cfg, p, p.pos_y + kStepOver);
    // A um palmo do chao mas depressa, ele ainda nao pousou: o baque, com dano e tremor, e' de fall_and_land().
    constexpr float kSoftLanding = 6.0f;
    const auto touches_ground = [&] { return p.vel_y <= 0.0f && p.vel_y > -kSoftLanding && p.pos_y <= ground.height + cfg.ground_tolerance; };
    p.on_ground = touches_ground();

    const WaterHere water = water_at(world, p);
    update_swimming(p, water);
    update_bank_climb(p, world, cfg, input, move_dir);
    if (g_physics.bank_climbing) g_physics.in_water = false;
    const bool in_water = g_physics.in_water;
    p.on_ground = !in_water && !g_physics.bank_climbing && touches_ground();
    p.ground_height = water.present ? std::max(ground.height, water.level) : ground.height;
    g_physics.ground_normal = ground.normal;

    // De onde a escalada de um barranco conta: o ultimo lugar em que dava para ficar de pe. Sem isto, um
    // pulo contra a parede e a escalada somariam as alturas.
    if ((p.on_ground && !ground.steep) || p.jetpack_active || g_physics.bank_climbing) g_physics.climb_base_y = p.pos_y;
    else g_physics.climb_base_y = std::min(g_physics.climb_base_y, p.pos_y);
    if (water.present) g_physics.climb_base_y = std::max(g_physics.climb_base_y, water.level);

    const bool climbing = p.on_ground && ground.steep && vec2_dot(move_dir, ground.downhill) < -0.2f &&
                          reaches_ledge(world, cfg, p.pos, vec2_scale(ground.downhill, -1.0f), g_physics.climb_base_y, true);
    const bool sliding = p.on_ground && ground.steep && !climbing;
    g_physics.sliding = sliding;
    return {ground, water, in_water, climbing, sliding};
}

// O tipo do solo so' vale para quem toca nele, e a agua segura mais quanto mais funda: entrar numa
// poca nao trava o passo, e voar sobre o mar nao fica lento.
static TerrainPhysicsProfile terrain_under(const Player& p, const PhysicsConfig& cfg, const Footing& footing) {
    const auto& [ground, water, in_water, climbing, sliding] = footing;
    const bool wading = !in_water && water.present && p.pos_y < water.level;
    TerrainPhysicsType terrain_type = in_water ? TerrainPhysicsType::Water : terrain_type_from_block(ground.surface);
    if (terrain_type == TerrainPhysicsType::Water && !in_water) terrain_type = TerrainPhysicsType::Normal;
    TerrainPhysicsProfile terrain = terrain_profile_for(terrain_type, cfg);
    if (wading) {
        terrain.speed_mult = lerp(terrain.speed_mult, cfg.terrain_water_speed, clamp01(water.depth / kSwimDepth));
        terrain_type = TerrainPhysicsType::Water;
        terrain.label = "Água";
    }
    g_physics.terrain = terrain_type;
    g_physics.terrain_name = terrain.label;
    return terrain;
}

static void swim(Player& p, const PhysicsConfig& cfg, const PlayerPhysicsInput& input, const WaterHere& water, float fixed_dt) {
    g_physics.jump_buffer_timer = 0.0f;
    g_physics.coyote_timer = 0.0f;

    // Longe da margem so' a mochila tira o jogador da agua: segurar o pulo gasta combustivel e libera o
    // teto da superficie. Parado, o tanque recarrega a metade da taxa de terra firme, senao entrar num
    // lago grande de tanque vazio seria armadilha.
    if (input.jump_held && !input.descend_held && p.jetpack_fuel > 0.0f) {
        p.jetpack_fuel = std::max(0.0f, p.jetpack_fuel - cfg.jetpack_fuel_consume * fixed_dt);
        g_physics.water_exit_thrust = true;
    } else if (!input.jump_held) {
        p.jetpack_fuel = std::min(100.0f, p.jetpack_fuel + cfg.jetpack_fuel_regen * 0.5f * fixed_dt);
    }

    flight_settle(g_physics.flight, g_physics.water_exit_thrust, fixed_dt);

    float swim_speed = cfg.jump_velocity * 0.7f;
    float swim_accel = cfg.swim_acceleration;
    const float below_surface = water.level - p.pos_y;
    if (input.jump_held && !input.descend_held) {
        p.vel_y = approach(p.vel_y, swim_speed, swim_accel * fixed_dt);
    } else if (input.descend_held && !input.jump_held) {
        p.vel_y = approach(p.vel_y, -swim_speed, swim_accel * fixed_dt);
    } else if (below_surface < kSwimDepth) {
        // Perto da superficie o corpo volta a boiar; fundo, fica onde parou.
        p.vel_y = approach(p.vel_y, std::min(2.0f, below_surface * 8.0f), swim_accel * fixed_dt);
    } else {
        p.vel_y = approach(p.vel_y, 0.0f, swim_accel * 0.5f * fixed_dt);
    }
}

// Pulo, voo e queda de quem nao esta' nadando nem escalando.
static void jump_and_fly(Player& p, const PhysicsConfig& cfg, const PlayerPhysicsInput& input, const Footing& footing, float fixed_dt) {
    Flight& flight = g_physics.flight;
    const bool sliding = footing.sliding;
    if (input.jump_pressed) g_physics.jump_buffer_timer = cfg.jump_buffer;
    else g_physics.jump_buffer_timer = std::max(0.0f, g_physics.jump_buffer_timer - fixed_dt);

    bool consume_jump = (g_physics.jump_buffer_timer > 0.0f) && (g_physics.coyote_timer > 0.0f);
    if (consume_jump) {
        p.vel_y = cfg.jump_velocity;
        p.on_ground = false;
        g_physics.jump_buffer_timer = 0.0f;
        g_physics.coyote_timer = 0.0f;
    }

    if (input.jump_released && p.vel_y > 0.0f && !flight.airborne) {
        p.vel_y -= cfg.gravity * (cfg.jump_cancel_multiplier - 1.0f) * fixed_dt;
    }

    const float height = p.pos_y - p.ground_height;     // sobre a agua, conta a superficie
    if (p.on_ground && !sliding) flight_settle(flight, false, fixed_dt);
    flight_climb(flight, p, cfg, input, !p.on_ground || sliding, height, fixed_dt);
    if (p.on_ground && !flight.burning && !(sliding && input.jump_held))   // senao o tanque vazio pairaria no paredao
        p.jetpack_fuel = std::min(100.0f, p.jetpack_fuel + cfg.jetpack_fuel_regen * fixed_dt);

    constexpr float kDustHeight = 2.5f;
    if (flight.dust_due && height <= kDustHeight) {
        flight.dust_due = false;
        if (!footing.water.present) raise_landing_dust(p, cfg, footing.ground.height, flight.fell_at);
    }
}

// Velocidade vertical e jato: escalando um barranco, nadando ou no ar e no chao.
static void move_vertical(Player& p, const PhysicsConfig& cfg, const PlayerPhysicsInput& input, const Footing& footing, float fixed_dt) {
    // De um solo que escorrega nao se pula: pulando sem parar, subiria qualquer paredao.
    if (p.on_ground && !footing.sliding) g_physics.coyote_timer = cfg.coyote_time;
    else g_physics.coyote_timer = std::max(0.0f, g_physics.coyote_timer - fixed_dt);

    g_physics.water_exit_thrust = false;
    Flight& flight = g_physics.flight;
    if (g_physics.bank_climbing) {
        g_physics.jump_buffer_timer = 0.0f;
        g_physics.coyote_timer = 0.0f;
        flight_settle(flight, false, fixed_dt);
        p.vel_y = cfg.jump_velocity * 0.5f;
    } else if (footing.in_water) {
        swim(p, cfg, input, footing.water, fixed_dt);
    } else {
        jump_and_fly(p, cfg, input, footing, fixed_dt);
    }
    // A chama aparece ate' o empuxo morrer, e no freio de pouso tambem com o tanque vazio.
    p.landing_assist_active = flight.braking;
    p.jetpack_active = flight.burning || flight.braking || flight.power > 0.02f;
    if (p.jetpack_active) p.jetpack_flame_anim += fixed_dt * 15.0f;
}

static void steer_body(Player& p, const PhysicsConfig& cfg, const PlayerPhysicsInput& input, const Footing& footing,
                       const TerrainPhysicsProfile& terrain, Vec2 move_dir, float fixed_dt) {
    const GroundContact& ground = footing.ground;
    const bool sliding = footing.sliding, in_water = footing.in_water;
    Flight& flight = g_physics.flight;
    float slope_mult = slope_speed_multiplier(ground.normal, move_dir, cfg);
    float target_speed = cfg.max_speed * terrain.speed_mult * slope_mult * (input.run ? cfg.run_multiplier : 1.0f) * input.pace;
    Vec2 target_vel = input.has_move ? vec2_scale(move_dir, target_speed) : Vec2{0.0f, 0.0f};

    const bool has_traction = p.on_ground || in_water;
    if (sliding) {
        slide_down(p, cfg, ground, move_dir, terrain.slide_mult, fixed_dt);
    } else if (flight.airborne) {
        flight_steer(flight, p, cfg, input, move_dir, fixed_dt);
    } else if (input.has_move) {
        float accel = has_traction ? (cfg.ground_acceleration * terrain.accel_mult) : cfg.air_acceleration;
        p.vel.x = approach(p.vel.x, target_vel.x, accel * fixed_dt);
        p.vel.y = approach(p.vel.y, target_vel.y, accel * fixed_dt);
    } else {
        // Atrito e' forca de parada, so' age sem comando: agindo sempre, areia, lama e agua travariam o
        // jogador. Quem diz que um terreno e' lento e' speed_mult.
        float decel = has_traction ? (cfg.ground_deceleration * terrain.decel_mult) : cfg.air_deceleration;
        p.vel.x = approach(p.vel.x, 0.0f, decel * fixed_dt);
        p.vel.y = approach(p.vel.y, 0.0f, decel * fixed_dt);
        float friction = has_traction ? (cfg.ground_friction * terrain.friction_mult) : cfg.air_friction;
        float speed = vec2_length(p.vel);
        if (speed > 1e-5f) {
            float damped = std::max(0.0f, speed - friction * fixed_dt);
            p.vel = vec2_scale(p.vel, damped / speed);
        }
    }

    float max_hspeed = cfg.max_speed * cfg.run_multiplier * 2.0f;
    float hspeed = vec2_length(p.vel);
    if (hspeed > max_hspeed && hspeed > 1e-5f) {
        p.vel = vec2_scale(p.vel, max_hspeed / hspeed);
    }
}

// false = fall_and_land() encerrou o passo.
static bool move_body(Player& p, const World& world, const PhysicsConfig& cfg, const Footing& footing, float fixed_dt) {
    const auto& [ground, water, in_water, climbing, sliding] = footing;
    const Flight& flight = g_physics.flight;
    bool attached = p.on_ground && !flight.burning;
    const bool was_attached = attached;
    const float sink_speed = std::max(0.0f, vec2_dot(p.vel, ground.downhill) * ground.slope);
    const bool may_climb = (p.on_ground && !sliding) || in_water;
    move_player_horizontal(p, world, cfg, vec2_scale(p.vel, fixed_dt), may_climb,
                           (sliding || climbing) ? ground.slope : 0.0f, attached);

    if (in_water) {
        float_in_water(p, world, fixed_dt);
    } else if (attached) {
        p.vel_y = 0.0f;
        if (!water.present) p.ground_height = p.pos_y;
    } else {
        p.on_ground = false;
        if (was_attached) p.vel_y = -sink_speed;   // perdeu o chao na beirada: sai com a queda que ja' trazia
        if (!fall_and_land(p, world, cfg, fixed_dt)) return false;
    }

    if (p.pos_y < 0.0f) {
        p.pos_y = 0.0f;
        p.vel_y = 0.0f;
        p.on_ground = true;
    }
    return true;
}

// So' as salas do distrito de interiores tem teto (interior_ceiling_at() devolve 1e9 no resto): o mundo
// nao sabe fazer teto de bloco, entao ele e' um limite de altura, abaixo do topo das paredes.
static void stop_at_ceiling(Player& p, const PhysicsConfig& cfg) {
    float in_ceiling = interior_ceiling_at(p.pos.x, p.pos.y) - cfg.collider_height;
    if (p.pos_y > in_ceiling) {
        p.pos_y = in_ceiling;
        if (p.vel_y > 0.0f) p.vel_y = 0.0f;
    }
}

static void turn_body(Player& p, const PhysicsConfig& cfg, const PlayerPhysicsInput& input, Vec2 move_dir, float fixed_dt) {
    const Flight& flight = g_physics.flight;
    // Voando depressa, quem puxa para tras freia de frente, inclinado para tras, e so' entao se vira.
    constexpr float kFastFlight = 4.0f, kAgainst = -0.5f;
    const float flying_speed = flight.airborne ? vec2_length(p.vel) : 0.0f;
    const bool backing = flying_speed > kFastFlight && vec2_dot(move_dir, p.vel) < kAgainst * flying_speed;
    if (input.has_move && !backing) {
        p.target_rotation = std::atan2(move_dir.x, move_dir.y) * (180.0f / kPi);
        if (p.target_rotation < 0.0f) p.target_rotation += 360.0f;
    }

    float rot_diff = p.target_rotation - p.rotation;
    while (rot_diff > 180.0f) rot_diff -= 360.0f;
    while (rot_diff < -180.0f) rot_diff += 360.0f;
    constexpr float kTurnInFlight = 6.0f;       // 1/s: sem apoio o corpo vira mais devagar
    p.rotation += rot_diff * std::min(1.0f, (flight.airborne ? kTurnInFlight : cfg.rotation_smoothing) * fixed_dt);
    while (p.rotation >= 360.0f) p.rotation -= 360.0f;
    while (p.rotation < 0.0f) p.rotation += 360.0f;

    if (p.rotation >= 315.0f || p.rotation < 45.0f) p.facing_dir = 0;
    else if (p.rotation < 135.0f) p.facing_dir = 1;
    else if (p.rotation < 225.0f) p.facing_dir = 2;
    else p.facing_dir = 3;
}

static void apply_single_physics_step(const PlayerPhysicsInput& input, float fixed_dt) {
    if (!g_world) return;
    Player& p = g_player;
    const World& world = *g_world;
    const PhysicsConfig& cfg = g_physics_cfg;

    begin_step(p, world, cfg);
    const Vec2 move_dir = input.has_move ? vec2_normalize(input.move) : Vec2{0.0f, 0.0f};
    const Footing footing = find_footing(p, world, cfg, input, move_dir);
    const TerrainPhysicsProfile terrain = terrain_under(p, cfg, footing);
    move_vertical(p, cfg, input, footing, fixed_dt);
    steer_body(p, cfg, input, footing, terrain, move_dir, fixed_dt);
    if (!move_body(p, world, cfg, footing, fixed_dt)) return;
    stop_at_ceiling(p, cfg);
    turn_body(p, cfg, input, move_dir, fixed_dt);
    p.can_jump = !input.jump_held;
}

void reset_player_physics_runtime(bool clear_timers) {
    g_physics.accumulator = 0.0f;
    g_physics.alpha = 0.0f;
    g_physics.prev_pos = g_player.pos;
    g_physics.prev_pos_y = g_player.pos_y;
    g_physics.prev_rotation = g_player.rotation;
    g_physics.render_pos = g_player.pos;
    g_physics.render_pos_y = g_player.pos_y;
    g_physics.render_rotation = g_player.rotation;
    g_physics.ground_normal = {0.0f, 1.0f, 0.0f};
    g_physics.collision_normal = {0.0f, 0.0f};
    g_physics.debug_ray_count = 0;
    g_physics.terrain = TerrainPhysicsType::Normal;
    g_physics.terrain_name = "Normal";
    g_physics.stepped = false;
    // Teleporte/respawn/Novo Jogo nao pode arrastar meio segundo de correcao de degrau.
    g_physics.step_visual_offset = 0.0f;
    g_physics.hit_x = false;
    g_physics.hit_z = false;
    g_physics.sliding = false;
    // Voo e saida da agua: limpos AQUI (respawn/Novo Jogo/teleporte), nao a cada frame.
    g_physics.flight = {};
    g_physics.water_exit_thrust = false;
    g_physics.bank_climbing = false;
    g_physics.climb_base_y = g_player.pos_y;
    if (clear_timers) {
        g_physics.jump_buffer_timer = 0.0f;
        g_physics.coyote_timer = 0.0f;
        g_physics.jump_was_held = false;
    }
    g_player.w = g_physics_cfg.collider_width;
    g_player.h = g_physics_cfg.collider_depth;
}

void step_player_physics(const PlayerPhysicsInput& input, float frame_dt) {
    if (!g_world) return;

    float dt = std::clamp(frame_dt, 0.0001f, 0.1f);
    float fixed_dt = g_physics_cfg.fixed_timestep;
    if (fixed_dt <= 0.0f) fixed_dt = 1.0f / 120.0f;

    // Acima de 120 quadros por segundo ha' quadros sem passo nenhum: o aperto do pulo fica guardado para
    // o proximo passo em vez de se perder.
    if (input.jump_pressed) g_physics.jump_buffer_timer = g_physics_cfg.jump_buffer;

    g_physics.accumulator += dt;
    float max_acc = fixed_dt * (float)std::max(1, g_physics_cfg.max_substeps);
    if (g_physics.accumulator > max_acc) g_physics.accumulator = max_acc;

    int steps = 0;
    while (g_physics.accumulator >= fixed_dt && steps < g_physics_cfg.max_substeps) {
        g_physics.prev_pos = g_player.pos;
        g_physics.prev_pos_y = g_player.pos_y;
        g_physics.prev_rotation = g_player.rotation;

        apply_single_physics_step(input, fixed_dt);

        g_physics.accumulator -= fixed_dt;
        steps++;
    }

    g_physics.alpha = clamp01(g_physics.accumulator / fixed_dt);
    g_physics.render_pos = vec2_lerp(g_physics.prev_pos, g_player.pos, g_physics.alpha);
    // ---- SUAVIZACAO DE DEGRAU ----
    // A interpolacao de passo fixo (prev->cur por alpha) suaviza no maximo UM frame, o que nao
    // resolve uma mudanca de altura aplicada num unico substep - lia como teletransporte. O offset
    // acumulado por lift_player (o chao subiu sob o jogador) decai a zero aqui, com dt de frame de
    // verdade, e e' subtraido da altura desenhada.
    //
    // Fica no RENDER, nao na fisica, de proposito: a colisao do substep seguinte precisa da altura
    // real. E fica em render_pos_y, nao em cada desenho, porque get_player_render_y() e' a fonte
    // unica lida pelo corpo do jogador, pela camera (camera.cpp) e pela ponta da arma
    // (get_weapon_muzzle_pos) - assim os tres sobem juntos, sem o corpo descolar da camera.
    //
    // 0.11s de constante: rapido o bastante pra nao dar sensacao de elevador, lento o bastante pra
    // a subida ser visivel. Um teleporte (respawn, porta) zera o offset em vez de arrastar meio
    // segundo de correcao - a mesma protecao que camera.cpp ja faz com o snap de 5 unidades.
    {
        float off = g_physics.step_visual_offset;
        if (std::fabs(off) > 2.5f) off = 0.0f;
        const float kStepSmoothTime = 0.11f;
        off = approach(off, 0.0f, (g_physics_cfg.step_height / kStepSmoothTime) * dt);
        if (std::fabs(off) < 0.0005f) off = 0.0f;
        g_physics.step_visual_offset = off;
    }
    g_physics.render_pos_y = lerp(g_physics.prev_pos_y, g_player.pos_y, g_physics.alpha) -
                             g_physics.step_visual_offset;

    float rot_a = g_physics.prev_rotation;
    float rot_b = g_player.rotation;
    float rot_delta = rot_b - rot_a;
    while (rot_delta > 180.0f) rot_delta -= 360.0f;
    while (rot_delta < -180.0f) rot_delta += 360.0f;
    g_physics.render_rotation = rot_a + rot_delta * g_physics.alpha;
    while (g_physics.render_rotation >= 360.0f) g_physics.render_rotation -= 360.0f;
    while (g_physics.render_rotation < 0.0f) g_physics.render_rotation += 360.0f;
}
