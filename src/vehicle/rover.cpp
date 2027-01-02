#include "vehicle/rover_internal.h"

#include "actions.h"
#include "camera.h"
#include "campaign/campaign.h"
#include "creatures.h"
#include "game_state.h"
#include "interiors.h"
#include "inventory_crafting.h"
#include "loose_objects.h"
#include "modules_building.h"
#include "physics/simulation.h"
#include "player_physics.h"
#include "rare_actions.h"
#include "raylib_platform.h"
#include "rumble.h"
#include "save_format.h"
#include "session_state.h"
#include "terrain_surface.h"
#include "ui/hud.h"
#include "world.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <string>

extern int g_base_x, g_base_y;
extern float g_base_energy, g_day_time;

namespace rover {
namespace {

using physics::Quat;

constexpr float kMass = 900.0f;
constexpr float kTorque = 230.0f, kMaxRpm = 3050.0f, kGear = 10.0f;
constexpr float kReverse = 4.2f;                // m/s
constexpr float kFrontSteer = 0.52f, kRearSteer = 0.42f;
constexpr float kSideGrip = 6.0f;               // m/s2 de curva que o motorista automatico permite
constexpr float kRangeKm = 9.5f;                // com a bateria cheia
constexpr float kLightsDrain = 0.004f;          // % por segundo
constexpr float kSolar = 0.012f, kBaseCharge = 1.6f;
constexpr float kChargeReach = 48.0f;           // m do centro da base
constexpr float kReach = 1.7f;                  // da lataria ate' a mao
constexpr float kStuckSeconds = 2.5f;

struct Rover {
    Saved saved;
    physics::Body body = physics::kNone;
    uint32_t generation = 0;
    bool driving = false;
    Vec2 player{};                              // onde o deixamos: se mudou, alguem o levou embora
    float steer = 0.0f, throttle = 0.0f, brake = 0.0f, hand_brake = 1.0f;
    Vec3 last_velocity{};
    bool fresh = true;                          // acabou de ser posto: a queda ate' o chao nao conta como batida
    int settle_steps = 0;
    float ram_wait = 0.0f, stuck = 0.0f, stuck_wait = 0.0f, unstick_wait = 0.0f;
    float halted = 0.0f;                        // segundos desde que deixou de andar para a frente
    bool warned_battery = false, warned_hull = false, warned_water = false;
    bool flat = false;                          // bateria acabou, e ainda nao voltou o bastante
    int modules_seen = -1;
    uint32_t obstacles = 0;
    uint32_t obstacles_world = 0;
    std::vector<physics::Pillar> pillars, new_pillars;      // os novos ainda nao foram conferidos com a lataria
    bool parking_known = false;
    Vec2 parking{};
    float parking_heading = 0.0f;
    bool prev_l = false, prev_r = false, prev_f = false;
    std::vector<physics::WheelState> wheels;
};
Rover s_rover;
SESSION_STATE(s_rover);

Vec3 v_forward(const Quat& q) { return physics::rotate(q, {0.0f, 0.0f, 1.0f}); }
Quat yaw_only(float degrees) { return physics::turn({0.0f, 1.0f, 0.0f}, degrees*kPi/180.0f); }

// Do ponto ate' a lataria de um rover posto em `at`, no plano dela; 0 = dentro.
float distance_to_hull(Vec2 from, Vec2 at, float degrees) {
    const float yaw = degrees*kPi/180.0f, dx = from.x - at.x, dz = from.y - at.y;
    const float side = std::fabs(dx*std::cos(yaw) - dz*std::sin(yaw)), front = std::fabs(dx*std::sin(yaw) + dz*std::cos(yaw));
    return std::hypot(std::max(0.0f, side - kHalfWidth), std::max(0.0f, front - kHalfLength));
}
float distance_to_hull(Vec2 from) {
    const Vec3 at = s_rover.saved.pose.position;
    return distance_to_hull(from, {at.x, at.z}, heading());
}

bool touches(const std::vector<physics::Pillar>& pillars, Vec2 at, float degrees, float margin) {
    return std::any_of(pillars.begin(), pillars.end(), [&](const physics::Pillar& pillar) {
        return distance_to_hull({pillar.foot.x, pillar.foot.z}, at, degrees) < pillar.radius + margin;
    });
}

float water_depth(const World& world, float x, float z) {
    float level = 0.0f;
    return terrain_water_level(world, x, z, level) ? level - terrain_surface_y(world, x, z) : 0.0f;
}

// Em linha reta, do meio do rover ate' o ponto: parede, modulo, rocha ou objeto da campanha no caminho, ou solo que
// passa de `highest`.
bool way_barred(const World& world, Vec2 from, Vec2 to, float highest) {
    constexpr float kInside = 1.2f, kStride = 0.4f, kWall = 0.6f;       // o que esta' debaixo dele nao barra
    const Vec2 way = vec2_sub(to, from);
    const float length = vec2_length(way);
    for (float run = kInside; run < length + kStride; run += kStride) {
        const Vec2 p = vec2_add(from, vec2_scale(way, std::min(run/std::max(length, 0.01f), 1.0f)));
        const int tx = world_to_tile(p.x), tz = world_to_tile(p.y);
        if (!world.in_bounds(tx, tz) || get_block_height(object_block_at(world, tx, tz)) + (float)world.stack_height_at(tx, tz) > kWall) return true;
        if (terrain_surface_y(world, p.x, p.y) > highest) return true;
    }
    return std::any_of(s_rover.pillars.begin(), s_rover.pillars.end(), [&](const physics::Pillar& pillar) {
        const Vec2 foot = vec2_sub({pillar.foot.x, pillar.foot.z}, from);
        const float along = std::clamp((foot.x*way.x + foot.y*way.y)/std::max(length*length, 1e-4f), 0.0f, 1.0f);
        // Quem ja' esta' dentro dele precisa poder sair.
        return vec2_length(foot) >= pillar.radius && vec2_length(vec2_sub(foot, vec2_scale(way, along))) < pillar.radius;
    });
}

// Pela porta do motorista; se nao houver lugar, por qualquer lado, e por fim mais longe.
void step_out() {
    const Vec3 at = s_rover.saved.pose.position;
    const float facing = heading(), yaw = facing*kPi/180.0f, s = std::sin(yaw), c = std::cos(yaw), floor = at.y - kModelDrop;
    std::vector<Vec2> sides = {{1.75f, 0.0f}, {-1.75f, 0.0f}, {1.75f, -1.3f}, {-1.75f, -1.3f}, {0.0f, -2.5f}, {0.0f, 2.5f}, {2.8f, 0.0f}, {-2.8f, 0.0f}};
    for (const float radius : {3.6f, 5.0f, 7.0f})
        for (int i = 0; i < 12; ++i) sides.push_back({radius*std::cos(kPi*(float)i/6.0f), radius*std::sin(kPi*(float)i/6.0f)});
    const Vec3 up = physics::rotate(s_rover.saved.pose.rotation, {0.0f, 1.0f, 0.0f});
    float best = 1e9f;
    Vec2 out{at.x + 1.75f*c, at.z - 1.75f*s};
    for (size_t i = 0; i < sides.size(); ++i) {
        const float dx = sides[i].x*c + sides[i].y*s, dz = -sides[i].x*s + sides[i].y*c, x = at.x + dx, z = at.z + dz;
        const int tx = world_to_tile(x), tz = world_to_tile(z);
        if (tx < 1 || tz < 1 || tx >= g_world->w - 1 || tz >= g_world->h - 1) continue;
        // Desnivel em relacao ao plano das rodas: na ladeira o chao de fora sobe ou desce com ele.
        const float plane = floor - (up.y > 0.7f ? (up.x*dx + up.z*dz)/up.y : 0.0f);
        const float step = std::fabs(terrain_support_y(*g_world, x, z) - plane);
        constexpr float kStep = 0.6f, kWade = 0.35f;
        bool blocked = way_barred(*g_world, {at.x, at.z}, {x, z}, 1e9f);
        for (const physics::Pillar& pillar : s_rover.pillars) blocked = blocked || std::hypot(pillar.foot.x - x, pillar.foot.z - z) < pillar.radius + 0.4f;
        const float cost = 0.1f*(float)i + (step > kStep ? 10.0f + 10.0f*step : 0.0f) + (water_depth(*g_world, x, z) > kWade ? 60.0f : 0.0f) +
                           (blocked ? 300.0f : 0.0f) + (g_world->get_ground(tx, tz) == Block::Lava ? 1000.0f : 0.0f);
        if (cost >= best) continue;
        best = cost;
        out = {x, z};
    }
    stand_player_at(*g_world, out.x, out.y);
    g_player.rotation = g_player.target_rotation = facing;
    reset_player_physics_runtime(true);
    g_physics.jump_was_held = act_down(Act::Jump);      // o freio de mao nao vira pulo
}

// ============= Lugar =============

// O rover inteiro cabe aqui, em chao seco e firme? Devolve a pose assentada na inclinacao do lugar.
bool fits(const World& world, float x, float z, float degrees, float roughest, physics::Pose& out) {
    const float yaw = degrees*kPi/180.0f, s = std::sin(yaw), c = std::cos(yaw);
    const float margin = 0.35f, across = kHalfWidth + margin, along = kHalfLength + margin;
    if (touches(s_rover.pillars, {x, z}, degrees, margin)) return false;
    const auto point = [&](float side, float front) { return Vec2{x + side*c + front*s, z - side*s + front*c}; };
    for (float front = -along; front <= along + 0.01f; front += along/4.0f) {
        for (float side = -across; side <= across + 0.01f; side += across/3.0f) {
            const Vec2 p = point(side, front);
            const int tx = world_to_tile(p.x), tz = world_to_tile(p.y);
            if (tx < 3 || tz < 3 || tx >= world.w - 3 || tz >= world.h - 3) return false;
            if (get_block_height(object_block_at(world, tx, tz)) + (float)world.stack_height_at(tx, tz) > 0.0f) return false;
            if (world.get_ground(tx, tz) == Block::Lava || water_depth(world, p.x, p.y) > 0.35f) return false;
        }
    }
    const auto height = [&](float side, float front) { const Vec2 p = point(side, front); return terrain_surface_y(world, p.x, p.y); };
    const float fl = height(kWheelX, kAxleZ[0]), fr = height(-kWheelX, kAxleZ[0]), bl = height(kWheelX, kAxleZ[2]), br = height(-kWheelX, kAxleZ[2]);
    const float middle = 0.25f*(fl + fr + bl + br);
    // As rodas nao podem ficar no ar nem a barriga raspar.
    for (float front = -kHalfLength; front <= kHalfLength + 0.01f; front += kHalfLength/4.0f) {
        for (float side = -kHalfWidth; side <= kHalfWidth + 0.01f; side += kHalfWidth/2.0f) {
            const float plane = middle + front*(fl + fr - bl - br)/(2.0f*(kAxleZ[0] - kAxleZ[2])) + side*(fl + bl - fr - br)/(4.0f*kWheelX);
            if (std::fabs(height(side, front) - plane) > roughest) return false;
        }
    }
    const float pitch = std::atan2(fl + fr - bl - br, 2.0f*(kAxleZ[0] - kAxleZ[2]));
    const float roll = std::atan2(fl + bl - fr - br, 4.0f*kWheelX);
    constexpr float kSteepest = 0.42f;              // 24 graus
    if (std::fabs(pitch) > kSteepest || std::fabs(roll) > kSteepest) return false;
    out.rotation = physics::multiply(yaw_only(degrees), physics::multiply(physics::turn({1.0f, 0.0f, 0.0f}, -pitch), physics::turn({0.0f, 0.0f, 1.0f}, roll)));
    out.position = vec3_add({x, middle + 0.06f, z}, physics::rotate(out.rotation, {0.0f, kModelDrop, 0.0f}));
    return true;
}

// Em circulos cada vez maiores, o lugar mais perto em que ele cabe.
template <class Accept>
bool nearest_fit(const World& world, Vec2 from, float first, float last, float degrees, float roughest, physics::Pose& out, Accept accept) {
    for (float radius = first; radius <= last; radius += 1.0f) {
        const int around = std::max(1, (int)(2.0f*kPi*radius/1.5f));
        for (int i = 0; i < around; ++i) {
            const float angle = 2.0f*kPi*(float)i/(float)around;
            const float x = std::round(from.x + radius*std::sin(angle)), z = std::round(from.y + radius*std::cos(angle));
            if (accept(x, z) && fits(world, x, z, degrees, roughest, out)) return true;
        }
    }
    return false;
}

bool away_from_buildings(float x, float z) {
    constexpr float kSlot = 6.5f, kSite = 7.0f, kDoor = 5.0f;
    for (const BuildSlotInfo& slot : g_build_slots)
        if (std::hypot((float)slot.x - x, (float)slot.y - z) < kSlot) return false;
    for (int i = 0; i < campaign::kSiteCount; ++i) {
        const campaign::SitePos at = campaign::site((campaign::Site)i);
        if (at.valid() && std::hypot((float)at.x - x, (float)at.z - z) < kSite) return false;
    }
    int spawn_x = 0, spawn_z = 0;
    base_spawn_tile(spawn_x, spawn_z);
    return std::hypot((float)spawn_x - x, (float)spawn_z - z) > kDoor;
}

// A vaga: chao livre na frente da eclusa, fora das obras e dos objetos da campanha.
void find_parking(const World& world) {
    if (s_rover.parking_known) return;
    int x = 0, z = 0;
    base_spawn_tile(x, z);
    physics::Pose pose;
    constexpr float kFacing = 0.0f;                 // de costas para a base: e' so' acelerar
    for (const float roughest : {0.12f, 0.30f, 0.60f}) {
        if (!nearest_fit(world, {(float)x + 6.0f, (float)z + 2.0f}, 0.0f, 60.0f, kFacing, roughest, pose, away_from_buildings)) continue;
        s_rover.parking = {pose.position.x, pose.position.z};
        s_rover.parking_heading = kFacing;
        s_rover.parking_known = true;
        return;
    }
    s_rover.parking = {(float)x + 6.0f, (float)z + 2.0f};
    s_rover.parking_known = true;
}

// O melhor assento neste ponto, mesmo que o lugar nao seja bom.
physics::Pose seated_at(const World& world, float x, float z, float degrees) {
    physics::Pose pose;
    constexpr float kAnyGround = 10.0f;
    if (fits(world, x, z, degrees, kAnyGround, pose)) return pose;
    return {{x, terrain_support_y(world, x, z) + kModelDrop + 0.1f, z}, yaw_only(degrees)};
}

// ============= Corpo =============

physics::VehicleSpec make_spec() {
    physics::VehicleSpec spec;
    const auto box = [&](Vec3 center, Vec3 half) { spec.hull.push_back({{center.x, center.y - kModelDrop, center.z}, half}); };
    box({0.0f, 0.74f, -0.05f}, {0.52f, 0.17f, 1.45f});      // chassi
    box({0.0f, 1.00f, 1.12f}, {0.46f, 0.15f, 0.42f});       // frente
    box({0.0f, 1.42f, -0.12f}, {0.55f, 0.52f, 0.60f});      // bancos e gaiola
    box({0.0f, 1.05f, -1.15f}, {0.52f, 0.20f, 0.42f});      // cacamba
    spec.mass = kMass;
    spec.center_of_mass = {0.0f, 0.52f - kModelDrop, 0.02f};
    spec.torque = kTorque;
    spec.max_rpm = kMaxRpm;
    spec.gear = kGear;
    spec.anti_roll = 6000.0f;
    spec.angular_damping = 0.35f;
    for (int axle = 0; axle < 3; ++axle) {
        for (const float side : {1.0f, -1.0f}) {
            physics::WheelSpec wheel;
            wheel.mount = {side*kWheelX, 0.86f - kModelDrop, kAxleZ[axle]};
            wheel.radius = kWheelRadius;
            wheel.width = kWheelWidth;
            wheel.travel_min = 0.22f;
            wheel.travel_max = 0.54f;
            wheel.spring_hz = 1.36f;
            wheel.damping = 0.62f;
            wheel.steer = axle == 0 ? kFrontSteer : axle == 2 ? -kRearSteer : 0.0f;
            wheel.brake = 900.0f;
            wheel.hand_brake = 2200.0f;
            spec.wheels.push_back(wheel);
        }
    }
    return spec;
}

void put(const physics::Pose& pose) {
    s_rover.saved.pose = pose;
    s_rover.saved.placed = true;
    s_rover.fresh = true;
    s_rover.settle_steps = 0;
    s_rover.stuck = 0.0f;
    loose::clear_around(pose.position.x, pose.position.z, 2.6f);
    if (!physics::alive(s_rover.body) || s_rover.generation != physics::generation()) {
        s_rover.body = physics::create_vehicle(make_spec(), pose);
        s_rover.generation = physics::generation();
        s_rover.wheels = physics::wheels(s_rover.body);
    } else {
        physics::place(s_rover.body, pose);
        physics::set_velocity(s_rover.body, {}, {});
    }
    physics::drive(s_rover.body, {0.0f, 0.0f, 0.0f, 1.0f});
}

bool ensure_body(const World& world) {
    physics::prepare(world);
    if (physics::alive(s_rover.body) && s_rover.generation == physics::generation()) return true;
    if (s_rover.saved.placed) {
        put(s_rover.saved.pose);
        // Quem salvou ao volante acorda do lado de fora, nao dentro da lataria.
        if (!s_rover.driving && distance_to_hull(g_player.pos) <= 0.0f && interior_at(g_player.pos.x, g_player.pos.y) < 0) step_out();
        return true;
    }
    if (!available()) return false;
    find_parking(world);
    put(seated_at(world, s_rover.parking.x, s_rover.parking.y, s_rover.parking_heading));
    if (campaign::story()) ui::avisar("O rover está pronto na vaga da base.");
    return true;
}

// Os objetos da campanha nao estao na grade de blocos: para o rover, sao pilares.
void place_campaign_obstacles(const World& world) {
    const std::vector<campaign::Obstacle> solids = campaign::obstacles();
    uint32_t key = (uint32_t)solids.size();
    for (const campaign::Obstacle& o : solids)
        key = (key*31u + (uint32_t)std::lround(o.x*8.0f)*7u + (uint32_t)std::lround(o.z*8.0f))*31u + (uint32_t)std::lround(o.radius*8.0f);
    if (s_rover.obstacles == key && s_rover.obstacles_world == physics::generation()) return;
    s_rover.obstacles = key;
    s_rover.obstacles_world = physics::generation();
    std::vector<physics::Pillar> pillars;
    for (const campaign::Obstacle& o : solids) {
        pillars.push_back({{o.x, terrain_surface_y(world, o.x, o.z), o.z}, o.radius, 2.6f});
        const bool known = std::any_of(s_rover.pillars.begin(), s_rover.pillars.end(),
                                       [&](const physics::Pillar& old) { return old.foot.x == o.x && old.foot.z == o.z && old.radius == o.radius; });
        if (!known) s_rover.new_pillars.push_back(pillars.back());
    }
    physics::set_pillars(pillars);
    s_rover.pillars = std::move(pillars);
}

// ============= Direcao =============

float grip_of(Block ground) {
    switch (ground) {
        case Block::Ice:  return 0.45f;
        case Block::Snow: return 0.70f;
        case Block::Sand: return 0.85f;
        default:          return 1.0f;
    }
}

// Batida: velocidade que sumiu num passo so', descontada a gravidade.
void feel_crash(Rover& r, Vec3 velocity) {
    const Vec3 jolt = vec3_sub(vec3_sub(velocity, r.last_velocity), {0.0f, -physics::kGravity*physics::kStep, 0.0f});
    constexpr float kHarmless = 2.2f, kPerSpeed = 4.0f;
    constexpr int kSettle = 90;
    if (++r.settle_steps > kSettle) r.fresh = false;
    if (const float hit = vec3_length(jolt); !r.fresh && hit > kHarmless) {
        constexpr float kHardest = 8.0f;
        if (r.driving) rumble(Rumble::Crash, (hit - kHarmless)/(kHardest - kHarmless));
        damage((hit - kHarmless)*kPerSpeed);
    }
    r.last_velocity = velocity;
}

// Volante e pedais. `along` = velocidade para a frente; `fast`, o modulo dela.
void take_controls(Rover& r, float along, float fast) {
    const float rate = 3.2f*physics::kStep;
    const Vec2 wheel = act_drive();
    r.steer += std::clamp(wheel.x - r.steer, -rate, rate);
    const float push = wheel.y;
    r.throttle = r.brake = r.hand_brake = 0.0f;
    constexpr float kRolling = 0.8f, kBeforeReverse = 0.25f;
    r.halted = along > kRolling ? 0.0f : r.halted + physics::kStep;
    // No gatilho esquerdo, frear e dar re' sao o mesmo gesto: entre um e outro ele para um instante.
    const bool only_braking = uses_pad() && push < 0.0f && r.halted < kBeforeReverse;
    if ((push > 0.0f ? along : -along) < -kRolling && push != 0.0f) {
        r.brake = std::fabs(push);                      // contra o movimento, primeiro freia
    } else if (only_braking) {
        r.brake = 1.0f;
    } else if (push != 0.0f) {
        r.throttle = push;
        if (push < 0.0f && along < -kReverse) r.throttle = 0.0f;
    } else {
        r.brake = fast < kRolling ? 1.0f : 0.07f;       // solto, vai parando sozinho
        if (fast < kRolling) r.hand_brake = 1.0f;
    }
    if (act_down(Act::Handbrake)) {
        r.throttle = 0.0f;
        r.hand_brake = 1.0f;
    }
}

void stall_in_water(Rover& r, const World& world) {
    const Vec3 at = physics::pose(r.body).position;
    constexpr float kFord = 1.15f;                      // agua acima do cubo das rodas afoga o motor
    const bool flooded = water_depth(world, at.x, at.z) > kFord;
    if (flooded) r.throttle = 0.0f;
    if (flooded && !r.warned_water)
        ui::avisar("Água funda demais para o rover. <Aperte R para voltar à margem.|Segure {roda} e escolha Desvirar o rover.>", ui::TipoAviso::Aviso);
    r.warned_water = flooded;
}

void grip_the_ground(Rover& r, const World& world) {
    for (size_t i = 0; i < r.wheels.size(); ++i) {
        if (!r.wheels[i].touching) continue;
        const Vec3 on = r.wheels[i].contact;
        const int tx = world_to_tile(on.x), tz = world_to_tile(on.z);
        if (world.in_bounds(tx, tz)) physics::set_grip(r.body, (int)i, grip_of(world.get_ground(tx, tz)));
    }
}

// Antes de cada passo de 1/60 s.
void before_step(World& world) {
    Rover& r = s_rover;
    if (!physics::alive(r.body) || !physics::awake(r.body)) return;
    const Vec3 velocity = physics::velocity(r.body);
    feel_crash(r, velocity);

    const Vec3 ahead = v_forward(physics::pose(r.body).rotation);
    const float along = vec3_dot(velocity, ahead), fast = std::max(std::fabs(along), 0.1f);

    // De perto do volante ao limite: quanto mais rapido, menos vira, e assim nao tomba.
    const float widest = std::atan(0.5f*(kAxleZ[0] - kAxleZ[2])*kSideGrip/(fast*fast));
    const float limit = std::min(1.0f, widest/kFrontSteer);
    physics::VehicleInput input;
    input.steer = r.steer*limit;                        // o volante responde no passo seguinte
    if (r.driving) {
        take_controls(r, along, fast);
        stall_in_water(r, world);
    }
    input.throttle = r.throttle;
    input.brake = r.brake;
    input.hand_brake = r.hand_brake;
    physics::drive(r.body, input);

    // Sem bateria anda no gerador de emergencia; sem casco, com o motor avariado.
    const bool broken = r.saved.hull <= 0.0f;
    physics::set_motor(r.body, kTorque*(broken ? 0.55f : 1.0f), kMaxRpm*(r.flat ? 0.18f : broken ? 0.32f : 1.0f));
    grip_the_ground(r, world);
}

// Quem esta' na frente da lataria em movimento se machuca, e o rover perde embalo. Sem casco, falta forca.
void ram_creatures(float dt) {
    Rover& r = s_rover;
    r.ram_wait = std::max(0.0f, r.ram_wait - dt);
    if (r.saved.hull <= 0.0f) return;
    const Vec3 velocity = physics::velocity(r.body);
    const float fast = std::hypot(velocity.x, velocity.z);
    constexpr float kHurts = 2.5f;
    if (fast < kHurts || r.ram_wait > 0.0f) return;
    const Vec3 at = r.saved.pose.position;
    const int harm = (int)std::lround(4.0f + 0.55f*fast*fast);      // 10 km/h: 8; 25 km/h: 31; 45 km/h: 90
    const float weight = creatures_struck(at.x, at.z, heading(), kHalfWidth, kHalfLength, velocity.x, velocity.z, harm);
    if (weight <= 0.0f) return;
    r.ram_wait = 0.35f;
    const float lost = std::min(0.6f, weight/(weight + kMass));
    physics::impulse(r.body, vec3_scale({velocity.x, 0.0f, velocity.z}, -lost*kMass), at);
    // Este tranco ja' e' cobrado aqui: nao conta de novo como batida em before_step().
    r.last_velocity = vec3_add(r.last_velocity, vec3_sub(physics::velocity(r.body), velocity));
    damage(std::min(12.0f, 14.0f*lost));
}

// Parado ao sol, a carga sobe um fio e some no primeiro metro: so' volta a valer com alguma folga.
bool watch_flat() {
    constexpr float kEmpty = 0.05f, kBack = 1.0f;       // %
    s_rover.flat = s_rover.saved.battery < (s_rover.flat ? kBack : kEmpty);
    return s_rover.flat;
}

void warn_no_air() { ui::avisar("Rover sem bateria nem ar: o traje gasta oxigênio.", ui::TipoAviso::Critico); }
void warn_no_hull() {
    ui::avisar("Rover sem casco: os golpes atingem você. <Aperte F para reparar.|Segure {roda} e escolha Reparar o casco.>", ui::TipoAviso::Critico);
}

void use_battery(float dt) {
    Saved& s = s_rover.saved;
    const Vec3 at = s.pose.position;
    const float before = s.battery;
    if (s_rover.driving) s.battery -= std::fabs(speed())*dt/(kRangeKm*10.0f);       // % por metro
    if (s.lights && s_rover.driving) s.battery -= kLightsDrain*dt;
    if (compute_daylight(std::fmod(g_day_time, kDayLength)/kDayLength) > 0.5f) s.battery += kSolar*dt;
    const bool home = std::hypot(at.x - (float)g_base_x, at.z - (float)g_base_y) < kChargeReach;
    constexpr float kReserve = 5.0f, kEnergyPerPercent = 0.08f;
    if (home && s.battery < 100.0f && campaign::base_powered() && g_base_energy > kReserve) {
        s.battery += kBaseCharge*dt;
        g_base_energy -= kBaseCharge*dt*kEnergyPerPercent;
    }
    s.battery = std::clamp(s.battery, 0.0f, 100.0f);
    if (const bool was_flat = s_rover.flat; watch_flat() && !was_flat && s_rover.driving) warn_no_air();
    constexpr float kLow = 20.0f;
    if (s.battery > kLow + 5.0f) s_rover.warned_battery = false;
    if (!s_rover.driving || s.battery >= before || s_rover.warned_battery || s.battery > kLow) return;
    s_rover.warned_battery = true;
    ui::avisar("Bateria do rover acabando. Ela recarrega perto da base.", ui::TipoAviso::Aviso);
}

void put_upright(const World& world) {
    if (s_rover.unstick_wait > 0.0f) return;
    const Vec3 at = s_rover.saved.pose.position;
    const float degrees = heading();
    physics::Pose pose;
    // Sai do buraco e da agua, mas nao atravessa parede nem ganha altura.
    constexpr float kClimb = 2.0f;
    const float highest = terrain_surface_y(world, at.x, at.z) + water_depth(world, at.x, at.z) + kClimb;
    const auto open = [&](float x, float z) { return !way_barred(world, {at.x, at.z}, {x, z}, highest); };
    for (const float roughest : {0.30f, 0.60f}) {
        if (!nearest_fit(world, {at.x, at.z}, 0.0f, 40.0f, degrees, roughest, pose, open)) continue;
        put(pose);
        s_rover.unstick_wait = 2.0f;
        s_rover.stuck_wait = 0.0f;
        return;
    }
    ui::avisar("Não há lugar firme por perto. <Aperte H para voltar à base.|Segure {roda} e escolha Voltar à base.>", ui::TipoAviso::Aviso);
}

// Algo nasceu onde ele esta': vai para o lugar livre mais perto, sem cair em cima de quem esta' a pe'.
void move_aside(const World& world) {
    const Vec3 at = s_rover.saved.pose.position;
    constexpr float kRoom = 2.5f;
    const auto free = [&](float x, float z) { return s_rover.driving || std::hypot(g_player.pos.x - x, g_player.pos.y - z) > kRoom; };
    physics::Pose pose;
    for (const float roughest : {0.30f, 0.60f}) {
        if (!nearest_fit(world, {at.x, at.z}, 1.0f, 20.0f, heading(), roughest, pose, free)) continue;
        put(pose);
        return;
    }
}

// Objeto da campanha que surgiu em cima dele, ou jogo gravado antes de haver objeto ali.
void clear_new_pillars(const World& world) {
    const std::vector<physics::Pillar> fresh = std::move(s_rover.new_pillars);
    s_rover.new_pillars.clear();
    const Vec3 at = s_rover.saved.pose.position;
    if (touches(fresh, {at.x, at.z}, heading(), 0.0f)) move_aside(world);
}

// Obra que terminou em cima dele.
void clear_new_module(const World& world) {
    Rover& r = s_rover;
    const int seen = r.modules_seen;
    r.modules_seen = (int)g_modules.size();
    if (seen < 0 || r.modules_seen <= seen) return;
    constexpr float kHalfTile = 0.5f;
    for (size_t i = (size_t)seen; i < g_modules.size(); ++i) {
        if (distance_to_hull({(float)g_modules[i].x, (float)g_modules[i].y}) > kHalfTile) continue;
        move_aside(world);
        return;
    }
}

void watch_for_trouble(float dt) {
    Rover& r = s_rover;
    constexpr float kStill = 0.35f;
    const bool still = vec3_length(physics::velocity(r.body)) < kStill;
    const bool trouble = still && (tipped() || (r.throttle != 0.0f));
    r.stuck = trouble ? r.stuck + dt : 0.0f;
    r.stuck_wait = std::max(0.0f, r.stuck_wait - dt);
    if (r.stuck < kStuckSeconds || r.stuck_wait > 0.0f) return;
    r.stuck_wait = 7.0f;
    ui::avisar(tipped() ? "O rover tombou. <Aperte R para desvirar.|Segure {roda} e escolha Desvirar o rover.>"
                        : "O rover está preso. <Aperte R para soltar.|Segure {roda} e escolha Soltar o rover.>", ui::TipoAviso::Aviso);
}

void carry_player() {
    const physics::Pose at = render_pose();
    g_player.pos = {at.position.x, at.position.z};
    const Vec3 velocity = physics::velocity(s_rover.body);
    g_player.vel = {velocity.x, velocity.z};
    g_player.pos_y = at.position.y;
    g_player.vel_y = 0.0f;
    g_player.ground_height = terrain_support_y(*g_world, g_player.pos.x, g_player.pos.y);
    g_player.on_ground = true;
    g_player.is_mining = false;
    g_player.jetpack_active = false;
    g_player.landing_assist_active = false;
    g_player.rotation = g_player.target_rotation = heading();
    reset_player_physics_runtime(false);
    g_physics.in_water = g_physics.submerged = false;
    s_rover.player = g_player.pos;
}

void show_panel() {
    const Saved& s = s_rover.saved;
    const ui::PainelRover panel{(int)std::lround(std::fabs(speed())*3.6f), (int)std::lround(s.battery), (int)std::lround(s.hull),
                                s.battery*0.01f*kRangeKm, s.lights};
    ui::campanha_rover(&panel);
}

}  // namespace

// ============= Estado =============

void write(SaveWriter& out) {
    const Saved& s = s_rover.saved;
    out.put((uint8_t)s.placed);
    for (const float v : {s.pose.position.x, s.pose.position.y, s.pose.position.z, s.pose.rotation.x, s.pose.rotation.y, s.pose.rotation.z,
                          s.pose.rotation.w, s.battery, s.hull}) out.put(v);
    out.put((uint8_t)s.lights);
}

Saved read(SaveReader& in) {
    Saved s;
    s.placed = in.read<uint8_t>() != 0;
    float sum = 0.0f;
    for (float* v : {&s.pose.position.x, &s.pose.position.y, &s.pose.position.z, &s.pose.rotation.x, &s.pose.rotation.y, &s.pose.rotation.z,
                     &s.pose.rotation.w, &s.battery, &s.hull}) {
        in.get(*v);
        sum += *v;
    }
    s.lights = in.read<uint8_t>() != 0;
    const Quat& q = s.pose.rotation;
    // Numero sem sentido: o rover volta novo para a vaga, em vez de sumir com a partida.
    constexpr float kNormSlack = 1e-3f;
    if (!in.ok() || !std::isfinite(sum) || !(std::fabs(q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w - 1.0f) < kNormSlack)) return {};
    s.battery = std::clamp(s.battery, 0.0f, 100.0f);
    s.hull = std::clamp(s.hull, 0.0f, 100.0f);
    return s;
}

void reset() {
    if (s_rover.driving) campaign::on_vehicle(false);
    physics::forget_world();
    s_rover = Rover{};
}

void restore(const Saved& saved) {
    s_rover = Rover{};
    if (!saved.placed || !g_world) return;
    // Lugar impossivel: volta novo para a vaga, como o resto do que read() recusa.
    const Vec3 at = saved.pose.position;
    constexpr float kEdge = 2.0f, kFarFromGround = 60.0f;
    if (!(at.x > kEdge && at.z > kEdge && at.x < (float)g_world->w - kEdge && at.z < (float)g_world->h - kEdge)) return;
    const float above = at.y - terrain_support_y(*g_world, at.x, at.z);
    if (!(std::fabs(above) < kFarFromGround)) return;
    s_rover.saved = saved;
    // A campanha aplainou o chao deste save antigo: nem enterrado, nem caindo do morro que havia.
    constexpr float kHighest = 3.0f;
    if (above < 0.0f || above > kHighest) s_rover.saved.pose = seated_at(*g_world, at.x, at.z, heading());
}

constexpr int kFirstMissionWithRover = 3;       // indice: a missao 3 (Caixa-preta) ja' foi cumprida
bool available() { return !campaign::story() || campaign::progress().mission >= kFirstMissionWithRover || s_rover.saved.placed; }
bool driving() { return s_rover.driving; }
bool has_air() { return s_rover.driving && !s_rover.flat; }
const Saved& state() { return s_rover.saved; }
float speed() { return vec3_dot(physics::velocity(s_rover.body), forward()); }
Vec3 forward() { return v_forward(s_rover.saved.pose.rotation); }

float heading() {
    const Vec3 ahead = forward();
    // De pe' no para-choque o nariz nao diz para onde ele aponta; as rodas dizem.
    const Vec3 flat = std::hypot(ahead.x, ahead.z) > 0.1f ? ahead : physics::rotate(s_rover.saved.pose.rotation, {0.0f, -1.0f, 0.0f});
    return std::atan2(flat.x, flat.z)*180.0f/kPi;
}

physics::Pose render_pose() {
    physics::Pose at = physics::alive(s_rover.body) ? physics::render_pose(s_rover.body) : s_rover.saved.pose;
    at.position = physics::to_world(at, {0.0f, -kModelDrop, 0.0f});
    return at;
}

const std::vector<physics::WheelState>& wheel_states() { return s_rover.wheels; }

float wheel_load_dust(int wheel) {
    if (wheel >= (int)s_rover.wheels.size()) return 0.0f;
    const physics::WheelState& w = s_rover.wheels[(size_t)wheel];
    if (!w.touching) return 0.0f;
    return clamp01(0.10f*(std::fabs(w.spin)*kWheelRadius - 2.5f) + 0.12f*w.slip);
}

void set_battery(float percent) { s_rover.saved.battery = std::clamp(percent, 0.0f, 100.0f); }

void place_at(float x, float z, float heading_degrees) {
    if (!g_world) return;
    physics::prepare(*g_world);
    put(seated_at(*g_world, x, z, heading_degrees));
}

void damage(float amount) {
    Saved& s = s_rover.saved;
    if (amount <= 0.0f || !s.placed) return;
    const bool had_hull = s.hull > 0.0f;
    s.hull = std::max(0.0f, s.hull - amount*campaign::difficulty().damage);
    if (had_hull && s.hull <= 0.0f && s_rover.driving) {
        s_rover.warned_hull = true;
        warn_no_hull();
        return;
    }
    constexpr float kWorrying = 30.0f;
    if (s.hull > kWorrying || s_rover.warned_hull || !s_rover.driving) return;
    s_rover.warned_hull = true;
    ui::avisar("Casco do rover avariado. <Aperte F para reparar.|Segure {roda} e escolha Reparar o casco.>", ui::TipoAviso::Aviso);
}

bool takes_heat(float dt) {
    if (!s_rover.driving || s_rover.saved.hull <= 0.0f) return false;
    damage(9.0f*dt);
    return true;
}

// ============= Ao alcance =============

bool in_reach() {
    if (s_rover.driving || !s_rover.saved.placed || g_player.hp <= 0) return false;
    if (interior_at(g_player.pos.x, g_player.pos.y) >= 0) return false;
    return distance_to_hull(g_player.pos) < kReach && std::fabs(g_player.pos_y - (s_rover.saved.pose.position.y - kModelDrop)) < 2.5f;
}

// Na vaga, com o rover largado longe, da' para traze-lo de volta.
const char* call_refusal() {
    constexpr float kAtParking = 4.0f, kFarFromHome = 60.0f;
    if (!available()) return "O rover ainda não chegou.";
    if (!s_rover.saved.placed || !s_rover.parking_known) return "Vá até a vaga do rover, na base.";
    const Vec3 at = s_rover.saved.pose.position;
    if (std::hypot(s_rover.parking.x - g_player.pos.x, s_rover.parking.y - g_player.pos.y) > kAtParking) return "Vá até a vaga do rover, na base.";
    return s_rover.driving || std::hypot(at.x - s_rover.parking.x, at.z - s_rover.parking.y) <= kFarFromHome ? "O rover já está aqui perto." : nullptr;
}

void call() {
    bring_home();
    ui::avisar("O rover voltou para a vaga.");
}

const char* prompt() { return in_reach() ? "Entrar no rover" : call_refusal() ? nullptr : "Chamar o rover"; }

// ============= Socorro =============

bool rolling() {
    constexpr float kSlow = 2.0f;
    return vec3_length(physics::velocity(s_rover.body)) > kSlow;
}

bool tipped() {
    constexpr float kTipped = 0.45f;
    return physics::rotate(s_rover.saved.pose.rotation, {0.0f, 1.0f, 0.0f}).y < kTipped;
}

bool stuck() { return s_rover.stuck_wait > 0.0f && !tipped(); }

void unstick() { put_upright(*g_world); }

void repair() {
    Saved& s = s_rover.saved;
    spend_cost(get_suit_repair_cost());
    s.hull = std::min(100.0f, s.hull + 25.0f);
    if (s.hull > 35.0f) s_rover.warned_hull = false;
    ui::avisar("Casco reparado (+25%).");
}

// ============= Entrar e sair =============

bool enter() {
    if (!g_world || !ensure_body(*g_world)) return false;
    Rover& r = s_rover;
    r.driving = true;
    r.steer = r.throttle = 0.0f;
    r.hand_brake = 1.0f;
    r.stuck = 0.0f;
    r.warned_battery = r.warned_hull = false;
    physics::wake(r.body);
    campaign::on_vehicle(true);
    show_tip("<W A S D|{acelerar}>", "<Dirigir. Espaço freia, L acende o farol, V sai|Acelerar   {frear} Frear   {farol} Farol   {entrar} Sair>",
             g_onboarding.shown_rover);
    if (watch_flat()) warn_no_air();
    if (r.saved.hull <= 0.0f) warn_no_hull();
    if (tipped() && !rolling()) unstick();
    carry_player();
    return true;
}

void leave() {
    Rover& r = s_rover;
    if (!r.driving) return;
    r.driving = false;
    r.steer = r.throttle = r.brake = 0.0f;
    r.hand_brake = 1.0f;
    physics::drive(r.body, {0.0f, 0.0f, 0.0f, 1.0f});
    campaign::on_vehicle(false);
    ui::campanha_rover(nullptr);
    if (!g_world || std::hypot(g_player.pos.x - r.player.x, g_player.pos.y - r.player.y) > 0.5f) return;     // ja' o levaram
    step_out();
}

void bring_home() {
    if (!g_world || !s_rover.saved.placed) return;
    s_rover.parking_known = false;                      // pode haver obra nova na vaga antiga
    if (!ensure_body(*g_world)) return;
    place_campaign_obstacles(*g_world);
    find_parking(*g_world);
    put(seated_at(*g_world, s_rover.parking.x, s_rover.parking.y, s_rover.parking_heading));
}

// ============= Quadro =============

bool update(World& world, float dt, bool use_pressed) {
    Rover& r = s_rover;
    physics::prepare(world);
    place_campaign_obstacles(world);            // antes: quem acorda fora da lataria nao pode cair dentro de um
    const bool exists = ensure_body(world);
    if (exists) {
        find_parking(world);
        clear_new_module(world);
        clear_new_pillars(world);
    }
    // Morte, H ou uma cena levaram o jogador: ele nao esta' mais aqui dentro.
    if (r.driving && std::hypot(g_player.pos.x - r.player.x, g_player.pos.y - r.player.y) > 0.5f) leave();

    bool used = false;
    if (use_pressed && r.driving) {
        constexpr float kSafe = 3.0f;
        if (vec3_length(physics::velocity(r.body)) > kSafe) ui::avisar("Pare o rover para sair.", ui::TipoAviso::Aviso);
        else leave();
        used = true;
    } else if (use_pressed && in_reach()) {
        used = enter();
    } else if (use_pressed && !call_refusal()) {
        call();
        used = true;
    }

    const bool lights = act_pressed(Act::Headlight, r.prev_l), right_up = act_pressed(Act::RightRover, r.prev_r), fix = act_pressed(Act::RepairRover, r.prev_f);
    r.unstick_wait = std::max(0.0f, r.unstick_wait - dt);
    if (r.driving) {
        if (lights) r.saved.lights = !r.saved.lights;
        if (right_up) do_rare(Act::RightRover);
        if (fix) do_rare(Act::RepairRover);
        constexpr float kTopSpeed = 13.0f;
        rumble(Rumble::Road, std::fabs(speed())/kTopSpeed);
    }

    physics::set_player_present(!r.driving);
    if (r.driving) physics::wake(r.body);
    physics::update(world, dt, before_step);
    if (!exists || !physics::alive(r.body)) return used;

    r.saved.pose = physics::pose(r.body);
    if (physics::awake(r.body)) r.wheels = physics::wheels(r.body);
    use_battery(dt);
    if (!r.driving) return used;
    ram_creatures(dt);
    watch_for_trouble(dt);
    carry_player();
    show_panel();
    return used;
}

}  // namespace rover
