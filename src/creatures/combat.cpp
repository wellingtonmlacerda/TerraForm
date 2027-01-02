#include "creatures/internal.h"

#include "actions.h"
#include "audio.h"
#include "building_interaction.h"       // using_tool
#include "campaign/campaign.h"
#include "campaign/death.h"
#include "loose_objects.h"
#include "game_state.h"
#include "inventory_crafting.h"
#include "lighting.h"
#include "player_physics.h"
#include "raymath.h"
#include "render_primitives.h"
#include "rumble.h"
#include "session_state.h"
#include "terrain_surface.h"
#include "ui/hud.h"
#include "ui_hud.h"
#include "vehicle/rover.h"
#include "world.h"

#include <array>

float g_laser_hit_timer = 0.0f;
std::vector<DamageNumber> g_damage_numbers;
SESSION_STATE(g_damage_numbers);
float g_player_hit_timer = 0.0f;
int g_player_hit_amount = 0;
float g_player_hit_dir_x = 0.0f, g_player_hit_dir_z = 0.0f;
SESSION_STATE(g_laser_hit_timer);
SESSION_STATE(g_player_hit_timer);
SESSION_STATE(g_player_hit_amount);
SESSION_STATE(g_player_hit_dir_x);
SESSION_STATE(g_player_hit_dir_z);

extern GameSettings g_settings;

namespace creatures {

std::vector<Corpse> g_corpses;
SESSION_STATE(g_corpses);

namespace {

constexpr float kMuzzleSeconds = 0.08f;
constexpr float kFlinchSeconds = 0.22f;
constexpr float kHpBarSeconds = 4.0f;           // igual a ui::kVidaInimigoSegundos
constexpr float kPlayerHitSeconds = 0.55f;
constexpr size_t kMaxDamageNumbers = 8;
constexpr float kHearShot = 40.0f;              // a pistola se ouve de longe

// ============= NIVEIS DA PISTOLA =============
// Dano, cadencia, alcance E aparencia saem da mesma linha (pedido do jogador: "nao quero apenas alterar
// uma variavel de dano"). A Mk III nao mata com um tiro so' quem tem 40 de vida: foi reclamacao dele.
struct WeaponTier {
    const char* name;
    int damage;
    float cooldown, range, hit_radius, trace, core_width, halo_width;
    Vector3 core, halo;
    float muzzle_radius;
    int ring_chunks;
    float ring_radius;
};
const WeaponTier kWeaponTiers[kWeaponMaxLevel] = {
    { "Mk I",   10, 0.33f, 35.0f, 0.80f, 0.13f, 0.055f, 0.16f, {0.85f, 0.97f, 1.00f}, {0.35f, 0.85f, 1.00f}, 0.120f, 11, 0.60f },
    { "Mk II",  16, 0.24f, 40.0f, 0.90f, 0.15f, 0.075f, 0.22f, {0.92f, 0.99f, 1.00f}, {0.45f, 0.90f, 1.00f}, 0.170f, 14, 0.75f },
    { "Mk III", 24, 0.16f, 46.0f, 1.00f, 0.17f, 0.100f, 0.30f, {1.00f, 1.00f, 1.00f}, {0.60f, 0.88f, 1.00f}, 0.230f, 18, 0.95f },
};
const WeaponTier& tier() { return kWeaponTiers[weapon_level() - 1]; }

int s_kills = 0;
std::array<int, kAllEnemyTypes> s_kills_by_type{};
SESSION_STATE(s_kills);
SESSION_STATE(s_kills_by_type);
float s_cooldown = 0.0f, s_trace_time = 0.0f, s_muzzle_time = 0.0f, s_heat = 0.0f, s_heat_puff = 0.0f;
Vec3 s_trace_a{}, s_trace_b{};
SESSION_STATE(s_cooldown);
SESSION_STATE(s_trace_time);
SESSION_STATE(s_muzzle_time);
SESSION_STATE(s_heat);
SESSION_STATE(s_heat_puff);
SESSION_STATE(s_trace_a);
SESSION_STATE(s_trace_b);
float s_shot_charge = 0.0f;
SESSION_STATE(s_shot_charge);

// ============= GATILHO =============
constexpr float kChargeDelay = 0.25f;           // ate' aqui foi so' um clique demorado
constexpr float kChargeFull = 1.10f;            // desde o tiro do aperto

struct Trigger {
    int buttons = 0;            // os apertados na ultima leitura
    int frame_buttons = 0;      // os apertados no comeco do quadro, com a pistola na mao ou nao
    bool read = false;          // alguem leu o gatilho neste quadro
    bool wanted = false;        // apertado durante a recarga: o tiro sai assim que der
    bool charging = false;
    float held = 0.0f;          // segundos desde o tiro do aperto
};
Trigger s_trigger;
SESSION_STATE(s_trigger);

int trigger_buttons() { return (act_down(::Act::Use) ? 1 : 0) | (act_down(::Act::UseKey) ? 2 : 0); }

float charge_level() { return s_trigger.charging ? clamp01((s_trigger.held - kChargeDelay)/(kChargeFull - kChargeDelay)) : 0.0f; }

// O som da carga comeca, sobe e acaba nestas duas funcoes, e em nenhum outro lugar.
void feed_charge(float dt) {
    const bool started = charge_level() > 0.0f;
    s_trigger.held += dt;
    const float level = charge_level();
    if (level <= 0.0f) return;
    laser_charge_sound(started ? ChargeSound::Level : ChargeSound::Start, level);
    rumble(Rumble::Charge, level);
}
void end_charge(ChargeSound how) {
    if (charge_level() > 0.0f) laser_charge_sound(how, charge_level());
    s_trigger.charging = false;
    s_trigger.held = 0.0f;
}

// Carregar custa o tiro do aperto, o tempo ate' soltar e uma recarga. O tiro carregado vale o que falta para esse
// ciclo render `gain` vezes o de clicar no mesmo tempo. A vantagem de verdade e' pagar a defesa uma vez so'.
float shot_damage(const WeaponTier& w, float charge) {
    if (charge <= 0.0f) return (float)w.damage;
    const float seconds = kChargeDelay + charge*(kChargeFull - kChargeDelay), gain = 1.0f + 0.05f*charge;
    return (float)w.damage*(gain*(seconds + w.cooldown)/w.cooldown - 1.0f);
}

Vector3 player_chest() { return {g_player.pos.x, g_player.pos_y + 0.95f, g_player.pos.y}; }

// ---- Golpes de cada tipo. Chamados a cada quadro do tempo de bater; `entered` = o primeiro. ----

void strike(Creature& c, bool entered) {
    const EnemyArchetype& a = enemy_archetype(c.type);
    if (c.attack.at_object) {
        if (!entered || !mission_target().hit) return;
        c.attack.landed = true;
        const Vector3 at{c.x + 0.7f*(c.attack.aim_x - c.x), c.y + 0.5f*a.scale, c.z + 0.7f*(c.attack.aim_z - c.z)};
        fx_sparks(at, {-c.attack.dir_x, 0.5f, -c.attack.dir_z}, 7, 3.0f, {1.0f, 0.78f, 0.45f});
        {
            const SoundFrom here(at.x, at.z);           // sonda ou farol: os dois sao de metal
            play_world_sound(WorldSound::MetalHit);
        }
        mission_target().hit(a.contact_damage);
        return;
    }
    const Habits& habits = habits_of(c.type);
    if (!entered || !player_in_reach(c, habits.reach, habits.cone)) return;
    c.attack.landed = true;
    hurt_player(a.contact_damage, c.x, c.z, a.name, 9.0f*(1.0f - a.flinch_scale));
}

// Bote: voa ate' onde o jogador estava quando ela saltou.
void leap(Creature& c, float dt) {
    Attack& attack = c.attack;
    const EnemyArchetype& a = enemy_archetype(c.type);
    const float t = std::min(attack.time/attack.hit, 1.0f);
    const float vx = (attack.aim_x - attack.from_x)/attack.hit, vz = (attack.aim_z - attack.from_z)/attack.hit;
    advance(c, vx, vz, dt, false);
    c.hop = 4.0f*0.62f*t*(1.0f - t);
    if (attack.landed || player_hidden()) return;
    if (distance_to(c, g_player.pos.x, g_player.pos.y) < 0.62f*a.attack_range + 0.15f && std::fabs(g_player.pos_y - c.y - c.hop) < 1.7f) {
        attack.landed = true;
        hurt_player(a.contact_damage, c.x, c.z, a.name, 1.5f);
    }
}

// Ariete do Bruto e investida do Alfa: direcao travada, quem sai da frente escapa.
void charge(Creature& c, float dt, float speed, float turn, int damage, float push) {
    Attack& attack = c.attack;
    const EnemyArchetype& a = enemy_archetype(c.type);
    if (turn > 0.0f && !attack.landed) {
        const float want = std::atan2(g_player.pos.y - c.z, g_player.pos.x - c.x);
        if (std::fabs(wrap_angle(want - c.yaw)) < 0.9f) turn_to(c, want, turn, dt);
    }
    const float ramp = std::min(1.0f, attack.time/0.18f);
    const bool free = advance(c, speed*ramp*std::cos(c.yaw), speed*ramp*std::sin(c.yaw), dt, false);
    const Habits& habits = habits_of(c.type);
    if (!attack.landed && !player_hidden()) {
        const float d = distance_to(c, g_player.pos.x, g_player.pos.y), nose = 0.42f*c.body.rig()->length + 0.55f;
        if (d < nose && facing(c, g_player.pos.x, g_player.pos.y) > 0.35f && std::fabs(g_player.pos_y - c.y) < 1.6f) {
            attack.landed = true;
            hurt_player(damage, c.x, c.z, a.name, push);
            attack.time = std::max(attack.time, attack.hit - 0.12f);
        }
    }
    if (!free && attack.time > 0.15f) {
        // Bateu na pedra: para seco e fica tonto.
        const Vector3 at{c.x + habits.radius*std::cos(c.yaw), c.y + 0.6f, c.z + habits.radius*std::sin(c.yaw)};
        fx_dust({at.x, c.y, at.z}, 0.7f, 8, 2.0f);
        fx_shake(0.35f, at);
        sound_at(play_creature_stomp_sound, 1.2f, c.x, c.z);
        attack.time = attack.hit;
        attack.rest *= 1.4f;
    }
}

void shoot(Creature& c, bool entered) {
    if (!entered) return;
    const EnemyArchetype& a = enemy_archetype(c.type);
    Vector3 from{c.x, c.y + 0.7f*a.scale, c.z};
    if (c.body.ready()) from = c.body.at(c.body.rig()->muzzle).position;
    Vector3 target = player_chest();
    if (a.projectile_gravity > 0.0f) target.y = g_player.pos_y + 0.1f;
    launch(c, from, target);
    fx_flash(from, 1.6f*a.projectile_radius + 0.10f, {a.eye_r, a.eye_g, a.eye_b}, 0.12f);
    fx_smoke(from, {std::cos(c.yaw), 0.3f, std::sin(c.yaw)}, 0.10f*a.scale, 0.8f, 0.20f);
    sound_at(play_creature_attack_hit_sound, 1.15f*a.sound_pitch, c.x, c.z);
}

// O uivo chama Rastejadores de fora da vista.
void howl(Creature& c, bool entered) {
    if (!entered) return;
    sound_at(play_creature_howl_sound, 1.0f, c.x, c.z);
    make_noise(c.x, c.z, 45.0f);
    int crawlers = 0;
    for (const Creature& other : g_creatures) crawlers += other.type == EnemyType::Crawler ? 1 : 0;
    const int wanted = std::min(g_settings.difficulty >= 2 ? 3 : 2, 4 - crawlers);
    const size_t before = g_creatures.size();
    const float x = c.x, z = c.z;           // a lista cresce: `c` pode deixar de valer
    for (int i = 0; i < wanted; ++i) {
        float sx = 0.0f, sz = 0.0f;
        if (!find_spawn_place(EnemyType::Crawler, x, z, 16.0f, 30.0f, true, sx, sz)) break;
        // Reforco nao entra no grupo de quem uivou: a etapa da campanha nao cresce sozinha.
        g_creatures.push_back(make_creature(EnemyType::Crawler, sx, sz));
    }
    for (size_t i = before; i < g_creatures.size(); ++i) alert_creature(g_creatures[i]);
}

void die(size_t index, Vector3 way) {
    Corpse corpse;
    corpse.creature = g_creatures[index];
    Creature& c = corpse.creature;
    const EnemyArchetype& a = enemy_archetype(c.type);
    c.hp = 0;
    c.hop = 0.0f;
    c.body.hurt(way, 1.0f, -1);
    ++s_kills;
    ++s_kills_by_type[(size_t)c.type];
    sound_at(play_creature_death_sound, a.sound_pitch, c.x, c.z);
    // A campanha ainda ve a lista com ela dentro; so' depois sai.
    report_kill(c);
    g_creatures.erase(g_creatures.begin() + (long)index);
    if (c.type == EnemyType::Guardian) boss_died(c);
    else if (a.elite) ui::avisar(std::string(a.name) + " abatido.");
    if (g_corpses.size() >= 10) g_corpses.erase(g_corpses.begin());
    g_corpses.push_back(corpse);
}

}  // namespace

void sound_at(void (*play)(float, float), float pitch, float x, float z) {
    const SoundFrom here(x, z);
    play(pitch, 1.0f);
}

void start_attack(Creature& c, Act act, float wind, float hit, float rest) {
    Attack& attack = c.attack;
    const float dx = g_player.pos.x - c.x, dz = g_player.pos.y - c.z, d = std::max(std::hypot(dx, dz), 0.05f);
    attack = {};
    attack.act = act;
    attack.wind = wind;
    attack.hit = hit;
    attack.rest = rest;
    attack.dir_x = dx/d;
    attack.dir_z = dz/d;
    attack.from_x = c.x;
    attack.from_z = c.z;
    attack.aim_x = g_player.pos.x;
    attack.aim_y = g_player.pos_y;
    attack.aim_z = g_player.pos.y;
    attack.side = rng_next_f01() < 0.5f ? 0 : 1;
    if (act != Act::Howl) sound_at(play_creature_windup_sound, enemy_archetype(c.type).sound_pitch*(act == Act::Shoot ? 0.9f : 1.0f), c.x, c.z);
}

void cancel_attack(Creature& c) {
    c.attack.act = Act::None;
    c.hop = 0.0f;
}

bool advance_attack(Creature& c, float dt) {
    Attack& attack = c.attack;
    if (attack.act == Act::None) return false;
    attack.time += dt;
    bool entered = false;
    if (attack.stage == Attack::Stage::Wind && attack.time >= attack.wind) {
        attack.stage = Attack::Stage::Hit;
        attack.time -= attack.wind;
        entered = true;
        attack.from_x = c.x;
        attack.from_z = c.z;
    }
    if (attack.stage == Attack::Stage::Hit && attack.time >= attack.hit && !entered) {
        attack.stage = Attack::Stage::Rest;
        attack.time -= attack.hit;
        if (c.type == EnemyType::Crawler && c.hop > 0.0f) fx_dust({c.x, c.y, c.z}, 0.16f, 3, 0.7f);
        c.hop = 0.0f;
    }
    if (attack.stage == Attack::Stage::Rest && attack.time >= attack.rest) {
        cancel_attack(c);
        return false;
    }
    if (c.type == EnemyType::Guardian) return true;     // os golpes dele moram em boss.cpp

    if (attack.stage == Attack::Stage::Wind) {
        // Acompanha o jogador ate' quase o fim do aviso; o resto e' o tempo de desviar.
        const EnemyArchetype& a = enemy_archetype(c.type);
        const float lock = attack.act == Act::Strike ? 0.0f : (attack.act == Act::Rush ? 0.62f : 1.0f);
        if (attack.time < lock*attack.wind) {
            const float to_x = attack.at_object ? mission_target().x : g_player.pos.x, to_z = attack.at_object ? mission_target().z : g_player.pos.y;
            const float dx = to_x - c.x, dz = to_z - c.z, d = std::max(std::hypot(dx, dz), 0.05f);
            attack.dir_x = dx/d;
            attack.dir_z = dz/d;
            const float reach = c.type == EnemyType::Crawler ? std::min(d, 4.2f) : d;
            attack.aim_x = c.x + attack.dir_x*reach;
            attack.aim_z = c.z + attack.dir_z*reach;
        }
        turn_to(c, std::atan2(attack.dir_z, attack.dir_x), 1.3f*a.turn_rate, dt);
        advance(c, 0.0f, 0.0f, dt);
        return true;
    }
    if (attack.stage == Attack::Stage::Rest) {
        advance(c, 0.0f, 0.0f, dt);
        return true;
    }
    switch (attack.act) {
        case Act::Strike:
            strike(c, entered);
            advance(c, 0.0f, 0.0f, dt);
            break;
        case Act::Rush:
            if (c.type == EnemyType::Crawler) leap(c, dt);
            else if (c.type == EnemyType::Brute) charge(c, dt, 6.5f, 0.45f, 20, 9.0f);
            else charge(c, dt, 10.0f, 0.0f, 22, 7.0f);
            break;
        case Act::Shoot:
            shoot(c, entered);
            advance(c, 0.0f, 0.0f, dt);
            break;
        case Act::Howl:
            advance(c, 0.0f, 0.0f, dt);
            howl(c, entered);           // por ultimo: a lista pode crescer
            break;
        default:
            break;
    }
    return true;
}

bool player_in_reach(const Creature& c, float reach, float cone) {
    if (player_hidden()) return false;
    const float d = distance_to(c, g_player.pos.x, g_player.pos.y);
    if (d > reach || g_player.pos_y - c.y > 0.75f*enemy_archetype(c.type).scale + 1.2f || c.y - g_player.pos_y > 2.2f) return false;
    if (d < 0.1f || cone <= -1.0f) return true;
    return ((g_player.pos.x - c.x)*c.attack.dir_x + (g_player.pos.y - c.z)*c.attack.dir_z)/d >= cone;
}

// O unico lugar em que uma criatura tira vida do jogador.
void hurt_player(int damage, float from_x, float from_z, const char* who, float push) {
    if (player_hidden() || g_player.hp <= 0) return;
    if (rover::driving() && rover::state().hull > 0.0f) {       // enquanto houver casco, ele leva o golpe
        rover::damage(0.8f*(float)damage);
        play_world_sound(WorldSound::MetalHit);
        return;
    }
    const int dealt = campaign::scaled_damage(damage);
    const float dx = from_x - g_player.pos.x, dz = from_z - g_player.pos.y, d = std::max(std::hypot(dx, dz), 0.01f);
    g_player.hp -= dealt;
    g_player_hit_dir_x = dx/d;
    g_player_hit_dir_z = dz/d;
    g_player_hit_timer = kPlayerHitSeconds;
    g_player_hit_amount = dealt;
    g_player.vel.x -= push*dx/d;
    g_player.vel.y -= push*dz/d;
    play_creature_attack_hit_sound(1.0f);
    rumble(Rumble::Hurt);
    if (g_player.hp <= 0) {
        g_player.hp = 0;
        player_died(DeathCause::Creature, who);      // o nome ja' diz o que matou
    }
}

bool ray_hits(const Creature& c, Vector3 origin, Vector3 way, float reach, float margin, RayHit& out) {
    const EnemyArchetype& a = enemy_archetype(c.type);
    const Rig* rig = c.body.rig();
    if (!c.body.ready()) {
        // Sem corpo montado (modelo ausente, primeiro quadro): uma esfera no meio dela.
        const Vector3 center{c.x, c.y + 0.5f*a.scale, c.z}, rel = Vector3Subtract(center, origin);
        const float along = Vector3DotProduct(rel, way), wide = margin + 0.35f*a.scale;
        if (along < 0.2f || along > reach || Vector3LengthSqr(rel) - along*along > wide*wide) return false;
        out = {along, Part::Body, -1};
        return true;
    }
    const Vector3 base = c.body.origin();
    {
        const Vector3 rel = Vector3Subtract({base.x, base.y + 0.5f*rig->height, base.z}, origin);
        const float along = Vector3DotProduct(rel, way), wide = 0.5f*rig->length + 0.6f*rig->height + 0.8f;
        if (Vector3LengthSqr(rel) - along*along > wide*wide || along < -wide || along > reach + wide) return false;
    }
    const Vector3 from = Vector3Subtract(origin, base);
    const float slack = 0.22f*margin*(c.type == EnemyType::Crawler ? 1.0f : 0.5f);
    RayHit best{reach, Part::Body, -1};
    for (const RigBox& box : rig->boxes) {
        const anim::Joint& joint = c.body.bones()[box.bone];
        if (joint.position.y > 100.0f) continue;        // placa que ja' caiu
        const Quaternion back = QuaternionInvert(joint.rotation);
        const Vector3 o = Vector3RotateByQuaternion(Vector3Subtract(from, joint.position), back);
        const Vector3 d = Vector3RotateByQuaternion(way, back);
        const float at[3] = {o.x, o.y, o.z}, go[3] = {d.x, d.y, d.z};
        const float low[3] = {box.low.x, box.low.y, box.low.z}, high[3] = {box.high.x, box.high.y, box.high.z};
        float enter = 0.0f, leave = best.distance;
        for (int k = 0; k < 3 && enter <= leave; ++k) {
            const float lo = low[k] - slack, hi = high[k] + slack;
            if (std::fabs(go[k]) < 1.0e-6f) {
                if (at[k] < lo || at[k] > hi) leave = -1.0f;
                continue;
            }
            const float t0 = (lo - at[k])/go[k], t1 = (hi - at[k])/go[k];
            enter = std::max(enter, std::min(t0, t1));
            leave = std::min(leave, std::max(t0, t1));
        }
        if (enter <= leave && enter < best.distance) best = {enter, box.part, box.bone};
    }
    // Ponto fraco: vale se o tiro chega ao nucleo sem outra parte do corpo na frente.
    const Vector3 core = c.body.at(rig->core).position, rel = Vector3Subtract(core, origin);
    const float along = Vector3DotProduct(rel, way), wide = 1.35f*rig->core_radius + 0.10f*margin;
    if (along > 0.0f && along < reach && Vector3LengthSqr(rel) - along*along < wide*wide) {
        const bool own_bone = best.bone < 0 || best.bone == rig->core->bone;
        if (own_bone || best.distance > along - 1.2f*rig->core_radius) best = {std::min(best.distance, along), Part::Core, rig->core->bone};
    }
    if (best.bone < 0) {
        // De raspao no tronco ainda conta (a mira do jogo sempre foi generosa).
        const Vector3 middle = c.body.at(rig->hit).position, off = Vector3Subtract(middle, origin);
        const float near_to = Vector3DotProduct(off, way), reach_to = 0.8f*rig->hit_radius + 0.35f*margin;
        if (near_to < 0.2f || near_to > reach || Vector3LengthSqr(off) - near_to*near_to > reach_to*reach_to) return false;
        best = {near_to, Part::Body, rig->hit->bone};
    }
    out = best;
    return true;
}

bool wound(size_t index, int damage, Vector3 at, Vector3 way, float push, Part part, int bone) {
    Creature& c = g_creatures[index];
    const EnemyArchetype& a = enemy_archetype(c.type);
    const bool weak = part == Part::Core;
    c.hp -= damage;
    c.perda = damage;
    c.flinch = kFlinchSeconds;
    c.mind.angry = 4.0f;
    c.flinch_weak = weak;
    if (c.type != EnemyType::Guardian) c.hp_bar_timer = kHpBarSeconds;     // ele usa a barra de chefe
    if (g_damage_numbers.size() >= kMaxDamageNumbers) g_damage_numbers.erase(g_damage_numbers.begin());
    g_damage_numbers.push_back({at.x, at.y + 0.15f, at.z, damage, kDamageNumberLife});
    if (c.hp <= 0) {
        die(index, way);
        return true;
    }
    c.body.hurt(way, (0.25f + 0.75f*a.flinch_scale)*(weak ? 1.7f : 1.0f), bone);
    if (c.hop <= 0.0f) {
        c.vel_x += push*a.flinch_scale*way.x;
        c.vel_z += push*a.flinch_scale*way.z;
    }
    // Interromper o golpe: qualquer tiro para o Rastejador; os outros, so' no ponto fraco, e so' no aviso.
    const bool winding = c.attack.act != Act::None && c.attack.stage == Attack::Stage::Wind;
    const bool rushing = c.attack.act == Act::Rush && c.type != EnemyType::Crawler;
    if (winding && !rushing && c.type != EnemyType::Guardian && (weak || c.type == EnemyType::Crawler)) {
        cancel_attack(c);
        c.stun = c.type == EnemyType::Crawler ? 0.18f : 0.45f;
        c.melee_wait = std::max(c.melee_wait, 0.6f);
        c.ranged_wait = std::max(c.ranged_wait, 1.0f);
    }
    if (c.type != EnemyType::Guardian) {
        alert_creature(c);
        const float x = c.x, z = c.z;
        for (Creature& other : g_creatures)
            if (distance_to(other, x, z) < 14.0f && !player_hidden()) alert_creature(other);
    }
    return false;
}

void combat_update(float dt) {
    s_cooldown = std::max(0.0f, s_cooldown - dt);
    s_trace_time = std::max(0.0f, s_trace_time - dt);
    s_muzzle_time = std::max(0.0f, s_muzzle_time - dt);
    s_heat = std::max(0.0f, s_heat - 0.34f*dt);
    g_laser_hit_timer = std::max(0.0f, g_laser_hit_timer - dt);
    // Sem estes decrementos os numeros ficavam travados na tela (bug relatado pelo jogador).
    g_player_hit_timer = std::max(0.0f, g_player_hit_timer - dt);
    for (size_t i = 0; i < g_damage_numbers.size();) {
        g_damage_numbers[i].timer -= dt;
        if (g_damage_numbers[i].timer <= 0.0f) g_damage_numbers.erase(g_damage_numbers.begin() + (long)i);
        else ++i;
    }
    // Cano quente solta um fio de fumaca.
    s_heat_puff -= dt;
    if (s_heat > 0.55f && s_heat_puff <= 0.0f) {
        s_heat_puff = 0.13f;
        fx_smoke(v3(get_weapon_muzzle_pos()), {}, 0.025f, 0.8f, 0.22f*s_heat);
    }
}

void corpses_update(float dt) {
    for (size_t i = 0; i < g_corpses.size();) {
        Corpse& corpse = g_corpses[i];
        Creature& c = corpse.creature;
        const bool boss = c.type == EnemyType::Guardian;
        const bool lying = c.body.settled();
        corpse.time += dt;
        c.flinch = std::max(0.0f, c.flinch - dt);
        BodyInput input;
        input.position = {c.x, c.y, c.z};
        input.yaw = 90.0f - c.yaw*RAD2DEG;
        input.dead = true;
        input.ground = ground_height;
        c.body.update(dt, input);
        if (!lying && c.body.settled() && c.type != EnemyType::Crawler) {
            const float size = 0.35f*c.body.rig()->height;
            fx_dust({c.x, c.y, c.z}, size, boss ? 26 : 10, boss ? 6.0f : 1.8f);
            fx_shake(boss ? 1.0f : 0.25f*size, {c.x, c.y, c.z});
            sound_at(play_creature_stomp_sound, boss ? 0.55f : 1.3f, c.x, c.z);
        }
        // Fica um tempo e a areia o leva.
        const float rest = boss ? 60.0f : 16.0f, sinking = boss ? 14.0f : 7.0f;
        const float t = (corpse.time - rest)/sinking;
        if (t >= 1.0f || distance_to(c, g_player.pos.x, g_player.pos.y) > kDespawnDist) {
            g_corpses.erase(g_corpses.begin() + (long)i);
            continue;
        }
        const float thick = c.body.rig() && c.body.rig()->ready ? 0.75f*c.body.rig()->height : 1.0f;
        corpse.sink = t > 0.0f ? thick*t*t*(3.0f - 2.0f*t) : 0.0f;
        ++i;
    }
}

void combat_reset() {
    s_kills = 0;
    s_kills_by_type.fill(0);
    g_damage_numbers.clear();
    g_creature_projectiles.clear();
    g_corpses.clear();
}

// A carga e o tiro carregado iluminam em volta; o tiro comum, nao.
void combat_collect_lights(std::vector<Light2D>& lights) {
    const float level = charge_level(), blast = s_muzzle_time > 0.0f ? s_shot_charge : 0.0f;
    if (std::max(level, blast) <= 0.0f) return;
    const Vec3 at = get_weapon_muzzle_pos();
    const Vector3& color = tier().halo;
    lights.push_back({at.x, at.z, at.y, 2.5f + 2.5f*level + 5.0f*blast, clamp01(0.45f*level + 0.85f*blast), color.x, color.y, color.z, false, 0.0f});
}

void draw_shots(bool glow) {
    if (!glow) return;
    const WeaponTier& w = tier();
    const float wider = 1.0f + 1.8f*s_shot_charge;
    if (s_trace_time > 0.0f) {
        const float alpha = clamp01(s_trace_time/(w.trace*(1.0f + s_shot_charge)));
        s_trace_a = get_weapon_muzzle_pos();        // o cano se mexe com o coice
        render_beam_3d(s_trace_a, s_trace_b, wider*w.halo_width, w.halo.x, w.halo.y, w.halo.z, 0.30f*alpha);
        render_beam_3d(s_trace_a, s_trace_b, wider*w.core_width*(0.5f + 0.5f*alpha), w.core.x, w.core.y, w.core.z, 0.9f*alpha);
    }
    if (s_muzzle_time > 0.0f)
        soft_disc(v3(get_weapon_muzzle_pos()), wider*w.muzzle_radius, w.core, 0.85f*clamp01(s_muzzle_time/kMuzzleSeconds));
    if (const float level = charge_level(); level > 0.0f) {
        const Vector3 muzzle = v3(get_weapon_muzzle_pos());
        const float pulse = level < 1.0f ? 1.0f : 1.0f + 0.14f*std::sin(20.0f*s_trigger.held);
        soft_disc(muzzle, (0.06f + 0.20f*level)*pulse, w.halo, 0.25f + 0.45f*level);
        soft_disc(muzzle, (0.02f + 0.07f*level)*pulse, w.core, 0.50f + 0.45f*level);
    }
    if (s_heat > 0.25f)
        soft_disc(v3(get_weapon_muzzle_pos()), 0.045f, {1.0f, 0.42f, 0.14f}, 0.55f*smooth01(0.25f, 1.0f, s_heat));
}

}  // namespace creatures

using namespace creatures;

float creatures_ray_distance(const Vec3& ray_o, const Vec3& ray_d, float reach) {
    RayHit hit;
    for (const Creature& c : g_creatures)
        if (ray_hits(c, v3(ray_o), v3(ray_d), reach, tier().hit_radius, hit)) reach = std::min(reach, hit.distance);
    size_t nest = 0;
    float distance = reach;
    return nest_ray(v3(ray_o), v3(ray_d), reach, distance, nest) ? distance : reach;
}

bool creature_weak_ahead(const Creature& c, const Vec3& ray_o, const Vec3& ray_d) {
    RayHit hit;
    return (c.type != EnemyType::Guardian || boss_state().core_open) &&
           ray_hits(c, v3(ray_o), v3(ray_d), tier().range, tier().hit_radius, hit) && hit.part == Part::Core;
}

// O que o tiro encontrou primeiro.
struct ShotTarget {
    float reach;
    RayHit hit;                 // da criatura
    int creature = -1;
    size_t nest = 0;
    bool at_nest = false, at_ground = false, at_object = false;
    bool anything() const { return creature >= 0 || at_ground || at_nest || at_object; }
};

static void aim_at_creatures(ShotTarget& shot, Vector3 origin, Vector3 way, float margin) {
    RayHit probe;
    for (size_t i = 0; i < g_creatures.size(); ++i)
        if (ray_hits(g_creatures[i], origin, way, shot.reach, margin, probe) && probe.distance < shot.reach) {
            shot.reach = probe.distance;
            shot.hit = probe;
            shot.creature = (int)i;
        }
    float nest_distance = shot.reach;
    shot.at_nest = nest_ray(origin, way, shot.reach, nest_distance, shot.nest);
    if (shot.at_nest) {
        shot.reach = nest_distance;
        shot.creature = -1;
    }
}

// O terreno para o tiro: nada de acertar quem esta' atras do morro.
static void stop_at_ground(ShotTarget& shot, Vector3 origin, Vector3 way) {
    if (!g_world) return;
    constexpr float kStep = 0.15f;
    auto inside = [&](float t) {
        const Vector3 p = Vector3Add(origin, Vector3Scale(way, t));
        const int tx = world_to_tile(p.x), tz = world_to_tile(p.z);
        if (!g_world->in_bounds(tx, tz)) return true;
        // O teto da coluna descarta quase todo o caminho sem calcular a superficie.
        const float above = get_block_height(object_block_at(*g_world, tx, tz)) + (float)g_world->stack_height_at(tx, tz);
        return p.y <= terrain_ceiling_y(*g_world, tx, tz) + above && p.y <= terrain_rest_y(*g_world, p.x, p.z);
    };
    for (float t = 0.3f; t < shot.reach; t += kStep) {
        if (!inside(t)) continue;
        float out = t - kStep, in = t;
        for (int i = 0; i < 6; ++i) (inside(0.5f*(out + in)) ? in : out) = 0.5f*(out + in);
        shot.reach = in;
        shot.at_ground = true;
        shot.creature = -1;
        break;
    }
}

static ShotTarget find_target(const Vec3& ray_o, const Vec3& ray_d, float charge) {
    const WeaponTier& w = tier();
    ShotTarget shot{w.range, {w.range, Part::Body, -1}};
    const Vector3 origin = v3(ray_o), way = v3(ray_d);
    aim_at_creatures(shot, origin, way, w.hit_radius);
    stop_at_ground(shot, origin, way);
    // Caixa ou pedra solta na frente: leva o tiro e sai do lugar.
    shot.at_object = loose::shoot(ray_o, ray_d, shot.reach, (14.0f + 6.0f*(float)weapon_level())*(1.0f + 2.5f*charge));
    if (shot.at_object) {
        shot.at_ground = false;
        shot.creature = -1;
    }
    return shot;
}

static void impact_flash(Vector3 at, Vector3 back, float charge) {
    const WeaponTier& w = tier();
    {
        const SoundFrom here(at.x, at.z);
        play_laser_impact_sound();
    }
    fx_flash(at, (0.16f + 0.05f*(float)weapon_level())*(1.0f + 1.4f*charge), w.core, 0.10f + 0.06f*charge);
    if (charge > 0.0f) fx_sparks(at, back, (int)std::lround(14.0f*charge), 5.5f, w.halo);
}

static void hit_object(Vector3 at, Vector3 back) {
    fx_sparks(at, back, 8, 3.6f, {1.0f, 0.72f, 0.36f});
    fx_chips(at, back, 3, 0.02f, {0.34f, 0.29f, 0.25f});
}

static void hit_ground(Vector3 at, float charge) {
    const WeaponTier& w = tier();
    const Vector3 normal = v3(terrain_surface_normal(*g_world, at.x, at.z));
    fx_sparks(at, Vector3Scale(normal, 0.9f), 6, 3.2f, {1.0f, 0.72f, 0.36f});
    fx_ring(at, w.ring_radius*(1.0f + 0.6f*charge), w.ring_chunks);
    fx_smoke(at, normal, 0.07f*(1.0f + charge), 1.1f, 0.24f);
    fx_scorch(at, (0.22f + 0.05f*(float)weapon_level())*(1.0f + charge));
}

struct Damage {
    float dealt;
    bool weak, guarded;
};

// Pode rebaixar hit.part: nucleo fechado do Guardiao conta como corpo.
static Damage damage_to(Creature& c, RayHit& hit, float raw, Vector3 back) {
    const EnemyArchetype& a = enemy_archetype(c.type);
    const Habits& habits = habits_of(c.type);
    // A defesa sai de CADA tiro, com piso 1: arma fraca sofre muito mais contra carapaca.
    float dealt = std::max(1.0f, raw - (float)a.defense);
    bool weak = hit.part == Part::Core, guarded = false;
    if (c.type == EnemyType::Guardian) {
        dealt = boss_damage(c, hit.part, hit.bone, raw, weak);
        guarded = !weak;
        if (!weak && hit.part == Part::Core) hit.part = Part::Body;     // nucleo fechado nao e' ponto fraco
    } else if (weak) {
        dealt = habits.weak_bonus*raw;
    } else if (hit.part == Part::Head) {
        dealt *= habits.head_bonus;
    } else if (hit.part == Part::Leg) {
        dealt *= 0.8f;
    } else if (hit.part == Part::Tail) {
        dealt *= 0.6f;
    }
    // De frente, o Bruto esta' atras dos paveses; cansado do ariete, nao.
    const bool tired = c.attack.act == creatures::Act::Rush && c.attack.stage == Attack::Stage::Rest;
    if (c.type == EnemyType::Brute && !weak && !tired && back.x*std::cos(c.yaw) + back.z*std::sin(c.yaw) > 0.35f) {
        dealt *= 0.5f;
        guarded = true;
    }
    return {dealt, weak, guarded};
}

static void creature_hit_feedback(const Creature& c, const Damage& damage, Vector3 at, Vector3 back) {
    const EnemyArchetype& a = enemy_archetype(c.type);
    const bool weak = damage.weak, guarded = damage.guarded;
    const Vector3 glow{a.eye_r, a.eye_g, a.eye_b};
    if (weak) {
        // Retorno proprio do ponto fraco: som, clarao na cor do nucleo e respingo.
        sound_at(play_creature_hit_weak_sound, a.sound_pitch, c.x, c.z);
        fx_flash(at, 0.30f + 0.12f*a.scale, glow, 0.16f);
        fx_sparks(at, back, 14, 4.5f, glow);
    } else if (guarded || a.hit_sound == HitSoundClass::Armored) {
        sound_at(play_creature_hit_armored_sound, a.sound_pitch, c.x, c.z);
        fx_sparks(at, back, guarded ? 9 : 6, 4.0f, {1.0f, 0.78f, 0.45f});
        fx_chips(at, back, 2, 0.03f, {0.30f, 0.26f, 0.24f});
    } else {
        sound_at(play_creature_hit_light_sound, a.sound_pitch, c.x, c.z);
        fx_sparks(at, back, 4, 2.6f, {1.0f, 0.78f, 0.45f});
        fx_chips(at, back, 4, 0.022f, {0.24f, 0.20f, 0.22f});
    }
    fx_smoke(at, back, 0.05f, 0.9f, 0.22f);
}

// O carregado corta o golpe de quem e' leve, onde quer que pegue, e a deixa um instante sem reagir.
static void stagger(Creature& c, float charge) {
    if (charge <= 0.0f || enemy_archetype(c.type).flinch_scale < 0.5f || c.hop > 0.0f) return;
    if (c.attack.act != creatures::Act::None) cancel_attack(c);
    c.stun = std::max(c.stun, 0.45f*charge);
    c.melee_wait = std::max(c.melee_wait, 0.6f);
    c.ranged_wait = std::max(c.ranged_wait, 1.0f);
}

static void hit_creature(ShotTarget& shot, Vector3 at, Vector3 way, float raw, float charge) {
    const size_t target = (size_t)shot.creature;
    Creature& c = g_creatures[target];
    const Vector3 back = Vector3Scale(way, -1.0f);
    const Damage damage = damage_to(c, shot.hit, raw, back);
    g_laser_hit_timer = damage.weak ? 0.20f : 0.12f;
    creature_hit_feedback(c, damage, at, back);
    if (wound(target, std::max(1, (int)std::lround(damage.dealt)), at, way, 2.6f + 6.5f*charge, shot.hit.part, shot.hit.bone)) return;
    stagger(c, charge);
}

static void fire(const Vec3& ray_o, const Vec3& ray_d, float charge) {
    const WeaponTier& w = tier();
    const float raw = shot_damage(w, charge);
    s_cooldown = w.cooldown;
    s_shot_charge = charge;
    s_muzzle_time = kMuzzleSeconds;
    s_heat = std::min(1.0f, s_heat + 0.42f*w.cooldown + 0.25f*charge);

    ShotTarget shot = find_target(ray_o, ray_d, charge);
    // O traco sai do cano, nao do olho da camera.
    s_trace_a = get_weapon_muzzle_pos();
    s_trace_b = vec3_add(ray_o, vec3_scale(ray_d, shot.reach));
    s_trace_time = w.trace*(1.0f + charge);
    if (charge > 0.0f) fx_shake(0.30f*charge, player_chest());      // o som deste ja' saiu, ao soltar
    else play_laser_fire_sound();
    rumble(Rumble::Shot);
    make_noise(g_player.pos.x, g_player.pos.y, kHearShot);
    if (!shot.anything()) return;

    const Vector3 way = v3(ray_d), at = v3(s_trace_b), back = Vector3Scale(way, -1.0f);
    impact_flash(at, back, charge);
    if (shot.at_object) {
        hit_object(at, back);
    } else if (shot.at_ground) {
        hit_ground(at, charge);
    } else {
        rumble(Rumble::Hit);
        if (shot.at_nest) {
            wound_nest(shot.nest, (int)std::lround(raw), at);
            g_laser_hit_timer = 0.12f;
        } else {
            hit_creature(shot, at, way, raw, charge);
        }
    }
}

void try_fire_laser_pistol(const Vec3& ray_o, const Vec3& ray_d, float dt) {
    if (g_onboarding.tip_timer <= 0.0f) show_tip("{usar}", "Segure para carregar o tiro", g_onboarding.shown_charge);
    Trigger& t = s_trigger;
    const int buttons = trigger_buttons(), pressed = buttons & ~t.buttons;
    t.buttons = buttons;
    t.read = true;
    if (pressed && !t.charging && using_tool()) t.wanted = true;
    if (t.charging) {
        const bool interacting = buttons == 2 && campaign::interact_in_reach();
        if (g_physics.submerged || interacting) end_charge(ChargeSound::Cancel);
        else if (buttons) feed_charge(dt);
        else {
            t.held += dt;
            const float charge = charge_level();
            const bool enough = charge >= kLeastLaserCharge;
            end_charge(enough ? ChargeSound::Release : ChargeSound::Cancel);
            if (enough) fire(ray_o, ray_d, charge);
        }
    }
    if (!t.wanted || s_cooldown > 0.0f) return;
    t.wanted = false;
    fire(ray_o, ray_d, 0.0f);
    t.charging = buttons != 0 && !g_physics.submerged;
    t.held = 0.0f;
}

void laser_trigger_frame() {
    Trigger& t = s_trigger;
    if (!t.read) {
        end_charge(ChargeSound::Cancel);
        t.wanted = false;
        t.buttons = t.frame_buttons;
    }
    t.read = false;
    t.frame_buttons = trigger_buttons();
}

float laser_charge() { return charge_level(); }
float laser_shot_charge() { return s_shot_charge; }
float laser_cooldown_fraction() { return clamp01(s_cooldown/tier().cooldown); }
float laser_heat() { return s_heat; }
int weapon_level() { return std::clamp(g_inventory[(int)Block::LaserPistol], 1, kWeaponMaxLevel); }
const char* weapon_level_name() { return tier().name; }
bool weapon_level_up() {
    const int level = weapon_level();
    if (level >= kWeaponMaxLevel) return false;
    g_inventory[(int)Block::LaserPistol] = level + 1;
    return true;
}

int creature_kills() { return s_kills; }
int creature_kills_of(EnemyType t) { return s_kills_by_type[(size_t)std::clamp((int)t, 0, kAllEnemyTypes - 1)]; }

void creature_stats_load(int kills) {
    reset_creature_state();                 // nada disso vai para o save: o mundo carregado comeca limpo
    s_kills = std::max(0, kills);
}
