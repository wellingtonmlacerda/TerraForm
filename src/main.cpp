#include "raylib_platform.h"
#include "actions.h"
#include "anim/spring.h"
#include "gfx/gfx.h"
#include "math_core.h"
#include "noise.h"
#include "blocks.h"
#include "textures.h"
#include "config_types.h"
#include "world.h"
#include "camera.h"
#include "config_io.h"
#include "game_state.h"
#include "player_physics.h"
#include "items_particles.h"
#include "inventory_crafting.h"
#include "modules_building.h"
#include "font.h"                // init_font/draw_text/estimate_text_w_px (font extraction stage)
#include "save_load.h"           // save_game/load_game (save_load extraction stage)
#include "ui/action_wheel.h"
#include "ui/dial.h"
#include "ui/map_screen.h"
#include "minimap.h"             // fog of war, waypoints, minimap/world map render (minimap extraction stage)
#include "render_primitives.h"   // render_quad/render_cube_3d/etc. (render_primitives extraction stage)
#include "aim_camera.h"
#include "player_visual.h"
#include "lighting.h"            // Light2D/g_lighting/lighting_environment (lighting extraction stage)
#include "sky.h"
#include "ui_hud.h"              // render_hud (ui_hud extraction stage)
#include "ui/hud.h"
#include "ui_menu.h"             // render_menus/update_menu_input (ui_menu extraction stage)
#include "building_interaction.h" // update_mining_and_placement (building_interaction extraction stage)
#include "ui_build_menu.h"        // render_build_menu/update_build_menu_input (menu de construcao)
#include "rare_actions.h"
#include "rumble.h"
#include "input.h"                // key_pressed: so' as teclas de desenvolvimento
#include "game_clock.h"           // game_frame_time/game_fps (relogio unico do jogo)
#include "campaign/campaign.h"
#include "campaign/campaign_props.h"
#include "campaign/death.h"
#include "creatures.h"            // update_creatures/creatures_draw
#include "audio.h"                // play_meteor_impact_sound
#include "terrain/terrain.h"
#include "base_interior.h"        // base_interior_draw (mobilia/plantas/teto das salas)
#include "interiors.h"             // interiors_update/interior_at (exterior selado + interiores)
#include "base_exterior.h"         // base_exterior_draw (o modelo proprio do exterior)
#include "prop_models.h"
#include "module_models.h"         // modules_draw (geometria propria de cada modulo)
#include "meteor_crater.h"
#include "world_parts.h"           // objects_draw e as outras partes do mundo
#include "session_state.h"
#include "terrain_surface.h"
#include "loose_objects.h"
#include "physics/physics.h"
#include "vehicle/rover.h"
#include "vegetation.h"
#include "weather.h"

// ===========================
// TERRAFORMA - o nome e a versao vivem em src/version.h (gerado do project() do CMake).
// (Antes: raylib 5.5 sobre rlgl - a nota "Win32 + OpenGL immediate mode" aqui era de antes da migracao.)
// ===========================

// ============= SISTEMA DE CORES CENTRALIZADO (UX) =============
// Cores funcionais - cada cor tem significado consistente
static const float kColorHp[]       = {0.90f, 0.14f, 0.18f, 1.0f};   // Vermelho - vida/dano
static const float kColorOxygen[]   = {0.20f, 0.85f, 0.55f, 1.0f};   // Verde - oxigenio
static const float kColorWater[]    = {0.25f, 0.65f, 0.95f, 1.0f};   // Azul - agua
static const float kColorEnergy[]   = {0.95f, 0.84f, 0.25f, 1.0f};   // Amarelo - energia
static const float kColorFood[]     = {0.85f, 0.65f, 0.25f, 1.0f};   // Laranja - comida
static const float kColorDanger[]   = {0.95f, 0.35f, 0.20f, 1.0f};   // Vermelho-laranja - perigo
static const float kColorSuccess[]  = {0.30f, 0.95f, 0.45f, 1.0f};   // Verde brilhante - sucesso
static const float kColorLocked[]   = {0.50f, 0.50f, 0.55f, 1.0f};   // Cinza - bloqueado
static const float kColorWarning[]  = {0.95f, 0.75f, 0.20f, 1.0f};   // Amarelo-laranja - aviso

// Cores de UI - paineis e textos
static const float kColorPanelBg[]      = {0.08f, 0.08f, 0.10f, 0.85f};  // Fundo de painel
static const float kColorPanelBorder[]  = {0.30f, 0.55f, 0.85f, 0.90f};  // Borda azul
static const float kColorTextPrimary[]  = {0.95f, 0.95f, 0.95f, 1.0f};   // Texto principal
static const float kColorTextSecondary[]= {0.70f, 0.70f, 0.75f, 0.90f};  // Texto secundario
static const float kColorHighlight[]    = {0.95f, 0.95f, 0.35f, 0.90f};  // Destaque amarelo
static const float kColorSelection[]    = {0.35f, 0.65f, 0.95f, 0.80f};  // Selecao azul

// ============= Resources & Global State =============
// BASE resources (stored in the base, modules fill these). Lost "static": respawn_player_at_base()/
// spawn_player_new_game() (extracted to player_physics.cpp) need external linkage to read/write
// some of these - same pattern as g_oxygen/g_water_res/etc. in textures.cpp.
float g_base_energy = 50.0f;   // 0..500 (energy stored in base)
float g_base_water = 50.0f;    // 0..200 (water stored in base)
float g_base_oxygen = 50.0f;   // 0..200 (oxygen stored in base)
float g_base_food = 50.0f;     // 0..200 (food stored in base)
float g_base_integrity = 100.0f;  // 0..100 (base structural integrity)

static constexpr float kBaseEnergyMax = 500.0f;
static constexpr float kBaseWaterMax = 200.0f;
static constexpr float kBaseOxygenMax = 200.0f;
static constexpr float kBaseFoodMax = 200.0f;
static constexpr float kBaseIntegrityMax_Global = 100.0f;  // For reference before full declaration

// ConstructionJob struct + g_construction_queue moved to modules_building.h/.cpp
// (verbatim) - this is the items_particles/modules_building/inventory_crafting
// extraction stage. modules_building.h (included above) supplies the "extern
// std::vector<ConstructionJob> g_construction_queue;" declaration this file relies on
// (build-menu render/input, build_physics_test_map). The clear_construction_queue()
// wrapper that used to live here is gone: it existed only because player_physics.cpp had
// just a forward declaration of ConstructionJob (an incomplete type, for which
// std::vector<T>::clear() is not guaranteed to work per the standard); now that
// player_physics.cpp includes modules_building.h directly (see its own comment), it
// calls g_construction_queue.clear() itself.

// PLAYER resources (suit tanks, refilled at base). Lost "static": respawn_player_at_base()/
// spawn_player_new_game() (extracted to player_physics.cpp) read/write these.
float g_player_oxygen = 100.0f;  // 0..100 (suit O2 tank)
float g_player_water = 100.0f;   // 0..100 (suit water tank)
float g_player_food = 100.0f;    // 0..100 (carried food)

// Integridade do traje (0..100) - dreno CONTINUO (nao timer-depois-dano como os outros
// perigos) enquanto longe do abrigo da base. So sobe reparando na hora (tecla F, custo em
// Metal/Components/Crystal - a MESMA carteira do upgrade de modulo, tecla R) - de proposito
// NAO gatilhado so na base, senao viraria so mais um item da rotina de recarga que ja
// existe la (ver "PLAYER IS AT BASE" em modules_building.cpp) e perderia a tensao real de
// escolha (upgrade vs. reparo) minerando. Chegar a 0 nao mata na hora - so amplifica o
// dreno de O2/agua/comida (ver suit_use_mult em modules_building.cpp/update_modules()).
float g_suit_integrity = 100.0f;

// Legacy compatibility (these map to player resources now). g_energy/g_food lost
// "static": spawn_player_new_game() (extracted to player_physics.cpp) writes them too.
float g_energy = 0.0f;        // Deprecated, use g_base_energy
float g_water_res = 0.0f;     // Deprecated, maps to g_player_water
float g_oxygen = 0.0f;        // Deprecated, maps to g_player_oxygen
float g_food = 100.0f;        // Deprecated, maps to g_player_food

// g_terraform/g_victory/g_co2_level/g_phase lost "static" here: world.cpp's
// recompute_terraform_score/update_phase/terraform_step/melt_ice_around (extracted from
// this file) need external linkage to read/write them from another translation unit -
// same pattern as g_oxygen/g_water_res/etc. in textures.cpp.
float g_terraform = 0.0f;     // 0..100 (computed)
bool g_victory = false;

// Atmosphere & Temperature (Realistic Terraforming)
float g_temperature = -60.0f;  // Starting temp in Celsius (Mars-like)
float g_co2_level = 0.0f;      // 0..100 (atmospheric CO2)
float g_atmosphere = 0.0f;     // 0..100 (atmosphere density)
TerraPhase g_phase = TerraPhase::Frozen;

static constexpr float kEnergyMax = 500.0f;
static constexpr float kTempFrozen = -20.0f;    // Below this: frozen
static constexpr float kTempThawing = 0.0f;     // Water can be liquid
// kTempThawing used to be needed here too (update_modules()'s global ice-melt timer used
// to compare against it directly), but update_modules() has since moved to
// modules_building.cpp (this stage), which keeps its own file-local copy of this same
// literal value instead (see the comment there) - same pattern already used by
// world.cpp (update_phase()/melt_ice_around()) below. kTempThawing itself is left here
// unused rather than removed, to keep this stage's diff minimal and low-risk.
// kTempHabitable/kTempTarget moved to world.cpp only (defined there, static to that TU):
// they were exclusively used by update_phase(), which moved there too.

// Unlock System - tracks total resources ever collected
// UnlockProgress struct moved to game_state.h (verbatim); g_unlocks (the instance) stays
// here since it's used throughout this file's build/unlock logic, not just by the
// feedback subsystem extracted into game_state.cpp. Lost "static": spawn_player_new_game()
// (extracted to player_physics.cpp) resets it on new game.
UnlockProgress g_unlocks;

// ============= SISTEMA DE ONBOARDING =============
// OnboardingState struct + g_onboarding instance moved to game_state.h/game_state.cpp
// (this is the game state / feedback / onboarding extraction stage).

// ============= CONFIGURACOES DE ACESSIBILIDADE =============
// GameSettings struct moved to game_state.h (verbatim); g_settings (the instance) stays
// owned here (not moved with the feedback subsystem into game_state.cpp), but it lost
// "static": ui_menu.cpp's render_menus()/update_menu_input() (the ui_menu extraction
// stage - Settings screen render + A/D value adjustment) now read/write it from another
// translation unit - same pattern as g_terrain_cfg/g_base_cfg etc. above.
GameSettings g_settings;

// Base location (landing site). g_base_x/g_base_y/g_show_build_menu/g_build_menu_selection
// lost "static": spawn_player_at_base()/spawn_player_new_game() (extracted to
// player_physics.cpp) read/write them - same pattern as g_oxygen/g_water_res/etc. in
// textures.cpp. Still owned by main.cpp: even though generate_base()/update_modules()
// (modules_building.cpp, this stage) and rebuild_modules_from_world() now read/write
// g_base_x/g_base_y too (via their own extern declarations), this file's build-menu
// render/input and HUD code remain their heaviest users, so they stay here for now.
int g_base_x = 0;
int g_base_y = 0;
bool g_show_build_menu = false;
int g_build_menu_selection = 0;
// Posicao do mouse na tela. g_mouse_x/g_mouse_y/g_mouse_left_clicked lost "static" here:
// ui_hud.cpp's render_hud() (extracted this stage - hotbar slot hit-testing, crosshair)
// needs external linkage to read them - same pattern as g_oxygen/g_water_res/etc. in
// textures.cpp.
int g_mouse_x = 0;
int g_mouse_y = 0;
bool g_mouse_left_clicked = false;  // Flag para clique esquerdo (single frame)
bool g_mouse_right_clicked = false; // Clique direito (single frame). Consumido pelo mapa-mundi
                                   // para remover marcador; a colocacao de bloco em jogo usa
                                   // IsMouseButtonDown direto, e o mapa retorna antes dela.

// BuildSlotInfo struct + g_build_slots moved to modules_building.h/.cpp (verbatim) - this
// is the items_particles/modules_building/inventory_crafting extraction stage.
// modules_building.h (included above) supplies the "extern std::vector<BuildSlotInfo>
// g_build_slots;" declaration this file relies on (build-menu render/input,
// generate_base(), build_physics_test_map).

// g_terrain_cfg/g_sky_cfg/g_mining_cfg/g_player_visual_cfg (and their *_config_path
// siblings below) lost "static" here: config_io.cpp's reload_terrain_config/
// reload_sky_config/reload_mining_config/reload_player_visual_config (extracted from
// this file) need external linkage to read/write them from another translation unit —
// same pattern as g_oxygen/g_water_res/etc. in textures.cpp. g_camera_cfg also lost
// "static" (it used to stay static here because only reload_camera_config, still defined
// in this file, touched it) now that camera.cpp reads it too (collision probing, mode
// tuning, etc.) via its own extern declaration. g_camera_config_path stays static: only
// reload_camera_config (still in this file) touches it.
TerrainConfig g_terrain_cfg = {};
SkyConfig g_sky_cfg = {};
CameraConfig g_camera_cfg = {};
MiningConfig g_mining_cfg = {};
PlayerVisualConfig g_player_visual_cfg = {};
// g_base_cfg also lost "static" here (same reasoning as g_terrain_cfg etc. above):
// modules_building.cpp's update_modules() (extracted from this file) now reads it
// (safe_radius, recharge_*_rate, repair_player_hp_per_sec, jetpack_refuel_per_sec) from
// another translation unit. Note this is only the instance losing "static" - the
// BaseConfig struct definition itself (config_types.h) is untouched by this stage.
BaseConfig g_base_cfg = {};
// g_map_cfg lost "static" here: minimap.cpp's render_minimap/render_world_map/add_waypoint/
// remove_nearest_waypoint (extracted from this file) need external linkage to read it from
// another translation unit - same pattern as g_terrain_cfg etc. above.
MapConfig g_map_cfg = {};
// g_minimap lost "static": spawn_player_new_game() (extracted to player_physics.cpp)
// resets its fog-of-war/waypoints on new game.
MiniMapRuntime g_minimap = {};
std::string g_terrain_config_path = "terrain_config.json";
std::string g_sky_config_path = "sky_config.json";
static std::string g_camera_config_path = "camera_config.json";
std::string g_mining_config_path = "mining_config.json";
std::string g_player_visual_config_path = "player_visual.json";

// struct World moved to world.h (see there for the type + its inline accessors); the
// out-of-line World::gen() terrain generator, and the terraforming free functions that
// used to sit near it in this file, moved to world.cpp.

// Forward declarations (gameplay/render below)
// save_game/load_game forward declarations removed: they moved to save_load.h (real,
// non-static declarations there now) as part of the save_load extraction stage.
// rebuild_modules_from_world/generate_base forward declarations removed: they moved to
// modules_building.h (real, non-static declarations there now) as part of the
// items_particles/modules_building/inventory_crafting extraction stage.
// surface_block_at/object_block_at/surface_height_at/get_block_height forward
// declarations removed: they moved to world.h (real, non-static declarations there now)
// as part of the world/terrain extraction.
// render_quad forward declaration removed: it now comes from render_primitives.h (included
// at the top of this file), whose real (non-forward) declaration supplies it - render_quad's
// definition moved out to render_primitives.cpp as part of the render_primitives/render_player
// extraction stage.
// draw_text forward declaration removed: it now comes from font.h (included at the top of
// this file), which is already visible here.
// set_toast forward declaration removed: it now comes from game_state.h (included at
// the top of this file), which is already visible here.
// reset_player_physics_runtime/step_player_physics forward declarations removed: they
// now come from player_physics.h (included at the top of this file), which also
// supplies the real (non-forward) PlayerPhysicsInput definition.
static void build_physics_test_map(World& world);

// ============= Gameplay State =============
// g_quit lost "static" here: ui_menu.cpp's update_menu_input() (Sair/ESC-from-main-menu
// handling, the ui_menu extraction stage) sets it from another translation unit now - the
// WinMain message loop and WindowProc below (still in this file) keep reading/writing it too.
bool g_quit = false;
static constexpr float TILE_PX = 16.0f;

// Sistema de zoom para melhor visibilidade
static float g_zoom = 2.0f;  // Zoom padrao 2x (tiles aparecem 32px)
static constexpr float kMinZoom = 1.5f;
static constexpr float kMaxZoom = 4.0f;

// g_world's definition moved to world.cpp (natural owner of the World type it points to);
// world.h supplies the "extern World* g_world;" declaration this file relies on.
// g_cam_pos lost "static" here: save_load.cpp's load_game() (extracted from this file)
// needs external linkage to write it on load - same pattern as g_shooting_stars below.
// This file keeps the definition (legacy 2D camera position, still used for smoothing
// elsewhere in this file).
Vec2 g_cam_pos = {0.0f, 0.0f};  // Mantido para compatibilidade temporaria

bool g_debug = false;  // painel de depuracao (F3)

// struct Player + g_player, TerrainPhysicsType/PhysicsRayDebug/PhysicsRuntime/
// PlayerPhysicsInput + g_physics, and get_player_render_pos()/get_player_render_y()
// moved to player_physics.h/.cpp (this is the player/physics extraction stage).
// player_physics.h (included at the top of this file) supplies the "extern Player
// g_player;" / "extern PhysicsRuntime g_physics;" declarations this file relies on.

// g_physics_cfg/g_physics_config_path lost "static": config_io.cpp's
// reload_physics_config needs external linkage to read/write them (same pattern as
// g_terrain_cfg above / g_oxygen etc. in textures.cpp).
PhysicsConfig g_physics_cfg = {};
std::string g_physics_config_path = "physics_config.json";

// g_inventory/g_selected moved to inventory_crafting.h/.cpp (this stage) - their natural
// owner among the modules extracted so far. inventory_crafting.h (included at the top of
// this file) supplies the "extern std::array<int, kBlockTypeCount> g_inventory;"/"extern
// Block g_selected;" declarations this file relies on (mining, HUD, hotbar, save/load,
// build menu); player_physics.cpp's spawn_player_new_game() (which grants the starter kit
// and resets the selected block) now gets them from that header too, instead of its own
// local extern declarations.

// Teclas de desenvolvimento: nao sao acao de jogador nenhum (actions.h) e nao existem no controle.
static bool g_prev_f3 = false;
static bool g_prev_f4 = false;
static bool g_prev_f6 = false;
static bool g_prev_f7 = false;

// g_place_cd lost "static" here: building_interaction.cpp's update_mining_and_placement()
// needs external linkage to read/write it from another translation unit - same pattern as
// g_prev_lmb above.
float g_place_cd = 0.0f;
static float g_drown_accum = 0.0f;

// Escala adaptativa do alcance dos objetos (0.40..1.0): se o FPS cai, o raio encolhe ate' sustentar de novo,
// e volta a crescer quando sobra.
static float g_render_quality = 1.0f;
static float g_render_quality_timer = 0.0f;

// Mining progress (estilo Minicraft/Minecraft: segurar para quebrar). All five lost
// "static" here: building_interaction.cpp's update_mining_and_placement() needs external
// linkage to read/write them from another translation unit - same pattern as g_prev_lmb
// above.
int g_mine_block_x = -1;
int g_mine_block_y = -1;
float g_mine_progress = 0.0f; // 0..1
int g_mine_hits = 0;
float g_mine_hit_timer = 0.0f;

// g_has_target/g_target_x/g_target_y/g_target_in_range lost "static" here: ui_hud.cpp's
// render_hud() (extracted this stage - target-info HUD line) needs external linkage to
// read them - same pattern as g_oxygen/g_water_res/etc. in textures.cpp.
bool g_has_target = false;
int g_target_x = 0;
int g_target_y = 0;
bool g_target_in_range = false;

// Target de colocacao (tile onde o RMB vai tentar colocar). All four lost "static" here:
// building_interaction.cpp's update_mining_and_placement() needs external linkage to
// read/write them from another translation unit - same pattern as g_prev_lmb above.
bool g_has_place_target = false;
int g_place_x = 0;
int g_place_y = 0;
bool g_place_in_range = false;

// Particle/ItemDrop structs + g_particles/g_drops/g_target_drop moved to
// items_particles.h/.cpp (verbatim) - this is the items_particles/modules_building/
// inventory_crafting extraction stage. items_particles.h (included above) supplies the
// extern declarations this file relies on (particle/drop rendering, raycast mining/
// placement, clear() on respawn/new-game/load_game).
//
// ShootingStar's struct definition moved to items_particles.h too (it was textually
// interleaved with Particle/ItemDrop here). update_shooting_stars() has since moved out too
// (the sky extraction stage, declared in sky.h now) but g_shooting_stars (the vector) stays
// right here in main.cpp: it is read/written directly by save_load.cpp's load_game() (clear
// on load) and by this file's own new-game/respawn reset code, not just by the sky system.
// g_shooting_stars lost "static" here: save_load.cpp's load_game() (extracted from this
// file) needs external linkage to clear it on load - same pattern as g_day_time/g_alerts/
// g_base_cfg losing "static" for modules_building.cpp's update_modules().
// Eventos do ceu: estrelas cadentes (camera-relative para parecer "longe" do mundo).
std::vector<ShootingStar> g_shooting_stars;

// Meteoro raro que cai de verdade no mundo (nao so um risco no ceu, como a estrela cadente
// acima) perto do jogador, deixando um Cristal (o recurso mais raro/valioso que ja existe
// no jogo - reaproveitado em vez de inventar um material novo) pra coletar. So 1 por vez,
// disparado raramente (ver update_meteors() abaixo).
std::vector<FallingMeteor> g_meteors;

// Chamado por save_load.cpp::load_game() - ver o comentario da declaracao la'. Um meteoro em
// voo foi mirado no mundo/base ANTIGOS; deixa-lo cair depois de carregar outro save escavaria
// a cratera (agora raio ~10) num ponto arbitrario do mundo novo.
void clear_falling_meteors() { g_meteors.clear(); }

// Chamado por world_slots.cpp ao entrar num mundo. g_alert_cooldowns (definido mais abaixo neste
// arquivo, junto de add_alert) suprime repeticao do MESMO texto de alerta por alguns segundos -
// util dentro de uma partida, errado entre partidas: um aviso disparado pouco antes de trocar de
// mundo continuava suprimido no mundo novo, e o jogador perdia a primeira ocorrencia dele.
void clear_alert_cooldowns();

// ModuleStatus enum + Module struct + g_modules moved to modules_building.h/.cpp
// (verbatim) - same stage as above. modules_building.h (included above) supplies the
// extern declarations this file relies on (world/minimap render, HUD, raycast placement/
// removal, build_physics_test_map).

// ============= Generate Base (Landing Site) =============
// generate_base() moved to modules_building.h/.cpp (verbatim) - this is the
// items_particles/modules_building/inventory_crafting extraction stage.
// modules_building.h (included at the top of this file) supplies its
// declaration; player_physics.cpp's spawn_player_new_game() (which calls it to
// set up the landing site on a new game) now gets it from that header too,
// instead of its own local forward declaration.

// GameState enum + g_state, the collect-popup globals,
// the feedback functions (set_toast/show_error/add_collect_popup/
// bounce_hotbar_slot), the onboarding functions (show_tip/
// update_onboarding), and the small xorshift RNG (g_rng/rng_next_u32/rng_next_f01) all
// moved to game_state.h/game_state.cpp (game state / feedback / onboarding extraction
// stage).

// g_day_time lost "static" here: modules_building.cpp's update_modules() (extracted from
// this file) now reads/writes it from another translation unit - same pattern as
// g_oxygen/g_water_res/etc. in textures.cpp. kDayLength itself lives in game_state.h now
// (was 6 duplicated static constexpr copies across this file/sky.cpp/lighting.cpp/
// minimap.cpp/modules_building.cpp/ui_menu.cpp - consolidated into one shared definition).
float g_day_time = 0.0f;

static float g_stats_timer = 0.0f;
// g_surface_dirty lost "static" here: world.cpp's terraform_step/melt_ice_around
// (extracted from this file) need external linkage to write it from another translation
// unit - same pattern as g_oxygen/g_water_res/etc. in textures.cpp.
bool g_surface_dirty = true;

// Estado deste arquivo que muda durante a partida (ver session_state.h). Os configs ficam de fora: sao
// os mesmos do inicio ao fim.
SESSION_STATE(g_base_energy);
SESSION_STATE(g_base_water);
SESSION_STATE(g_base_oxygen);
SESSION_STATE(g_base_food);
SESSION_STATE(g_base_integrity);
SESSION_STATE(g_player_oxygen);
SESSION_STATE(g_player_water);
SESSION_STATE(g_player_food);
SESSION_STATE(g_suit_integrity);
SESSION_STATE(g_energy);
SESSION_STATE(g_water_res);
SESSION_STATE(g_oxygen);
SESSION_STATE(g_food);
SESSION_STATE(g_terraform);
SESSION_STATE(g_victory);
SESSION_STATE(g_temperature);
SESSION_STATE(g_co2_level);
SESSION_STATE(g_atmosphere);
SESSION_STATE(g_phase);
SESSION_STATE(g_unlocks);
SESSION_STATE(g_settings);
SESSION_STATE(g_base_x);
SESSION_STATE(g_base_y);
SESSION_STATE(g_show_build_menu);
SESSION_STATE(g_build_menu_selection);
SESSION_STATE(g_mouse_x);
SESSION_STATE(g_mouse_y);
SESSION_STATE(g_mouse_left_clicked);
SESSION_STATE(g_mouse_right_clicked);
SESSION_STATE(g_minimap);
SESSION_STATE(g_cam_pos);
SESSION_STATE(g_debug);
SESSION_STATE(g_place_cd);
SESSION_STATE(g_drown_accum);
SESSION_STATE(g_render_quality);
SESSION_STATE(g_render_quality_timer);
SESSION_STATE(g_mine_block_x);
SESSION_STATE(g_mine_block_y);
SESSION_STATE(g_mine_progress);
SESSION_STATE(g_mine_hits);
SESSION_STATE(g_mine_hit_timer);
SESSION_STATE(g_has_target);
SESSION_STATE(g_target_x);
SESSION_STATE(g_target_y);
SESSION_STATE(g_target_in_range);
SESSION_STATE(g_has_place_target);
SESSION_STATE(g_place_x);
SESSION_STATE(g_place_y);
SESSION_STATE(g_place_in_range);
SESSION_STATE(g_shooting_stars);
SESSION_STATE(g_meteors);
SESSION_STATE(g_day_time);
SESSION_STATE(g_stats_timer);
SESSION_STATE(g_surface_dirty);

// ============= Font =============
// init_font()/draw_text()/estimate_text_w_px() (and the file-local g_font_base) moved to
// font.h/font.cpp (verbatim) - the font extraction stage. font.h (included at the top of
// this file) supplies the declarations this file relies on.

// ============= Save/Load =============

// rebuild_modules_from_world() moved to modules_building.h/.cpp (verbatim) - same stage
// as generate_base() above. modules_building.h (included at the top of this file)
// supplies its declaration. save_game()/load_game() themselves moved to save_load.h/.cpp
// (verbatim) - the save_load extraction stage; save_load.h (included at the top of this
// file) supplies their declarations.

// approach()/place_player_near()/find_spawn_x()/spawn_player_at_base()/
// respawn_player_at_base()/spawn_player_new_game() moved to player_physics.h/.cpp (this
// is the player/physics extraction stage). player_physics.h supplies the declarations
// this file relies on (place_player_near/find_spawn_x are unused outside that module,
// so they are not declared here).

// update_map_tick()/add_waypoint()/remove_nearest_waypoint()/clear_all_waypoints()/
// render_minimap()/render_world_map() (and the file-local get_minimap_color() helper)
// moved to minimap.h/minimap.cpp (verbatim) - the minimap extraction stage. minimap.h
// (included at the top of this file) supplies the declarations this file relies on.

static void build_physics_test_map(World& world) {
    const int cz = world.h / 2;
    const int x0 = 24;
    const int x1 = std::min(world.w - 24, x0 + 380);
    const int z0 = std::max(4, cz - 40);
    const int z1 = std::min(world.h - 5, cz + 40);
    const int16_t base_h = 24;

    for (int z = z0; z <= z1; ++z) {
        for (int x = x0; x <= x1; ++x) {
            world.set(x, z, Block::Air);
            world.set_ground(x, z, Block::Stone);
            world.set_height(x, z, base_h);
        }
    }

    // Lanes de material: gelo, areia, pedra e lama.
    for (int x = x0; x <= x1; ++x) {
        for (int z = cz - 34; z <= cz - 26; ++z) world.set_ground(x, z, Block::Ice);
        for (int z = cz - 20; z <= cz - 12; ++z) world.set_ground(x, z, Block::Sand);
        for (int z = cz - 6; z <= cz + 2; ++z) world.set_ground(x, z, Block::Stone);
        for (int z = cz + 8; z <= cz + 16; ++z) world.set_ground(x, z, Block::Organic);
    }

    // Buracos e gaps.
    for (int x = 72; x <= 94; ++x) {
        for (int z = cz - 2; z <= cz + 2; ++z) world.set_height(x, z, 8);
    }
    for (int x = 146; x <= 157; ++x) {
        for (int z = cz + 10; z <= cz + 16; ++z) world.set_height(x, z, 4);
    }

    // Escadas.
    for (int i = 0; i < 10; ++i) {
        int sx = 110 + i * 2;
        int16_t h = (int16_t)(base_h + i * 2);
        for (int x = sx; x < sx + 2; ++x) {
            for (int z = cz + 20; z <= cz + 26; ++z) world.set_height(x, z, h);
        }
    }

    // Rampa longa.
    for (int x = 190; x <= 256; ++x) {
        int16_t h = (int16_t)(base_h + (x - 190) / 3);
        for (int z = cz + 22; z <= cz + 34; ++z) world.set_height(x, z, h);
    }

    // Plataformas altas.
    for (int x = 300; x <= 332; ++x) {
        for (int z = cz - 14; z <= cz - 2; ++z) world.set_height(x, z, base_h + 16);
    }
    for (int x = 334; x <= 366; ++x) {
        for (int z = cz - 14; z <= cz - 2; ++z) world.set_height(x, z, base_h + 24);
    }

    // Obstaculos para testar colisao/step.
    for (int x = 214; x <= 224; x += 2) world.set(x, cz - 1, Block::Stone);
    for (int x = 238; x <= 248; x += 2) world.set(x, cz - 1, Block::Iron);
    world.set(272, cz + 12, Block::Copper);
    world.set(274, cz + 12, Block::Coal);
    world.set(276, cz + 12, Block::Crystal);

    // Degraus baixos de 1 tile para step-climb.
    for (int i = 0; i < 8; ++i) {
        int x = 40 + i * 6;
        int16_t h = (int16_t)(base_h + ((i & 1) ? 2 : 1));
        for (int z = cz - 10; z <= cz - 6; ++z) world.set_height(x, z, h);
    }

    world.rebuild_surface_cache();
    g_surface_dirty = true;
    g_modules.clear();
    g_construction_queue.clear();
    g_build_slots.clear();
    rebuild_modules_from_world();

    g_base_x = x0 + 8;
    g_base_y = cz - 1;
    spawn_player_at_base();
    g_cam_pos = g_player.pos;
}

// get_block_height/surface_block_at/object_block_at/surface_height_at/is_mineable/
// block_hits_required moved to world.cpp (declarations now in world.h); called from
// many places below unrelated to World generation itself (physics, mining, rendering).


// TerrainPhysicsProfile/GroundProbeResult structs and terrain_type_from_block()...
// step_player_physics() moved to player_physics.h/.cpp (this is the player/physics
// extraction stage). reload_camera_config() below is unrelated to this move (it stays
// here, see comment on its own declaration in config_io.h for why).
// reload_camera_config: special case, NOT moved into config_io.cpp with the other 5
// reload_*_config wrappers. See the comment on its declaration in config_io.h for the
// full reasoning — in short, after loading CameraConfig it also re-clamps the live
// g_camera object. Camera3D (g_camera's type) has since moved to camera.h/.cpp (this
// phase of the plan), so the original blocker (config_io.cpp having no complete Camera3D
// definition) is gone; reload_camera_config just hasn't been relocated too, since doing
// so isn't needed for the camera extraction itself. It still reuses the generic
// reload_config<Cfg> template from config_io.h for the path-search/read/apply-overrides
// plumbing, same as the other 5.
bool reload_camera_config(bool) {
    bool loaded = reload_config<CameraConfig>("camera_config.json", g_camera_cfg, apply_camera_config_overrides,
                                               &g_camera_config_path);
    g_camera.distance = std::clamp(g_camera.distance, g_camera.min_distance, g_camera.max_distance);
    g_camera.pitch = std::clamp(g_camera.pitch, g_camera.min_pitch, g_camera.max_pitch);
    return loaded;
}


// ============= Crafting =============
// ============================================================================
// MODULE & RESOURCE SYSTEM - Complete Gameplay Loop
// ============================================================================

// CraftCost struct moved to inventory_crafting.h/.cpp (verbatim) - this is the
// items_particles/modules_building/inventory_crafting extraction stage.
// inventory_crafting.h (included at the top of this file) supplies it.

// ModuleStats struct moved to modules_building.h/.cpp (verbatim) - same stage.
// modules_building.h (included at the top of this file) supplies it.

// Construction in progress
static constexpr float kBaseIntegrityMax = 100.0f;
static constexpr float kBaseIntegrityDecayRate = 0.5f;  // Per minute without workshop

// get_module_stats() moved to modules_building.h/.cpp (verbatim) - this is the
// items_particles/modules_building/inventory_crafting extraction stage.
// modules_building.h (included at the top of this file) supplies its
// declaration.

// get_module_cost() moved to inventory_crafting.h/.cpp (verbatim) - same stage.
// inventory_crafting.h (included at the top of this file) supplies it.

// can_afford()/spend_cost() forward declarations removed: both moved to
// inventory_crafting.h/.cpp (verbatim, with can_afford/spend_cost/refund_cost
// deduplicated into a single pointer-to-member table - see the comment above
// can_afford() in inventory_crafting.cpp), so inventory_crafting.h (included at
// the top of this file) now supplies real declarations instead.

// module_cost_string() moved to inventory_crafting.h/.cpp (verbatim) - same stage.

// get_module_status()/status_string() moved to modules_building.cpp (verbatim,
// both stay static there - grep confirms neither is called anywhere outside this
// module, pre-existing dead code from before this refactor).

// start_construction() moved to modules_building.h/.cpp (verbatim) -
// modules_building.h supplies its declaration.

// UnlockRequirement struct + get_unlock_requirement() moved to
// modules_building.cpp (verbatim, both stay file-local/static there - only used
// internally by is_unlocked/check_unlocks/unlock_progress_string, all in the same
// file).

// is_unlocked()/check_unlocks()/unlock_progress_string() moved to
// modules_building.h/.cpp (verbatim) - modules_building.h supplies their
// declarations. check_unlocks() needs this external linkage for a new reason beyond
// main.cpp's own call site: items_particles.cpp's on_pickup_item() now also calls it,
// from another translation unit.

// cost_string() moved to inventory_crafting.h/.cpp (verbatim) - inventory_crafting.h
// supplies its declaration. module_cost() (the instant right-click placement path's own,
// much cheaper cost function) was removed this session - it was a real cost exploit, not an
// intentional second pricing tier. Both the right-click path and the build-menu/
// construction-queue path now call get_module_cost() exclusively.

// can_afford()/spend_cost()/refund_cost() moved to inventory_crafting.h/.cpp,
// WITH the one deliberate behavior-preserving change of this stage: the three
// near-identical 10-line bodies (each hand-listing the same 10 CraftCost fields
// against g_inventory[(int)Block::X]) are now a single pointer-to-member table
// iterated by all three - see inventory_crafting.cpp for the verification notes.

// spawn_block_particles()/drop_item_for_block()/drop_spawn_y_for_block()/
// spawn_item_drop()/on_pickup_item()/update_item_drops() moved to
// items_particles.h/.cpp (verbatim) - this is the items_particles/
// modules_building/inventory_crafting extraction stage. items_particles.h
// (included at the top of this file) supplies the declarations this file relies
// on (raycast mining/placement in update_game, further below). on_pickup_item()
// is not declared there - it is only called internally by update_item_drops()
// (which moved to the same file), so it stays static inside items_particles.cpp.

// ============= OpenGL Setup =============
// setup_opengl() moved to win32_platform.h/.cpp (verbatim, stays static there) - the
// win32_platform extraction stage. It is only ever called from WinMain (also moved there),
// so it needed no declaration anywhere else.

// Primitivas 2D: render_primitives.h. Corpo do jogador: player_visual.h.
// try_spawn_tree/terraform_step/recompute_terraform_score/update_phase/melt_ice_around
// moved to world.cpp (declarations now in world.h).

// update_shooting_stars() forward declaration removed from here: update_modules()
// (the only caller in this file, back when this comment was written) moved out of this
// file first, then update_shooting_stars() itself moved to sky.h/.cpp (verbatim) - the sky
// extraction stage. modules_building.cpp's update_modules() keeps calling it exactly as
// before, now via sky.h's declaration instead of its own forward declaration's original
// target in this file.

// update_modules() moved to modules_building.h/.cpp (verbatim) - this is the
// items_particles/modules_building/inventory_crafting extraction stage.
// modules_building.h (included at the top of this file) supplies its
// declaration; update_game() (further below) calls it exactly as before.

// ============= Renderizacao 3D (Estilo Minicraft) =============

// render_cube_outline_3d/render_cube_3d moved to render_primitives.h/.cpp (render_primitives
// extraction stage) - render_cube_3d_tex below stays here for now (not part of that stage's
// list) and keeps calling render_cube_outline_3d via render_primitives.h's declaration.

// render_plane_3d() moved to render_primitives.h/.cpp (lost "static" there) - creatures.cpp
// needs it now for the laser-scorch ground decal (mesma tecnica ja usada aqui pra
// chao/agua/poeira de pouso - render_cube_3d lia como "blocos flutuando", nao decal de chao,
// ver memoria da sessao "rendering_vfx_lessons").

static void render_physics_debug_3d() {
    if (!g_debug) return;

    Vec2 rp = get_player_render_pos();
    float ry = get_player_render_y();
    float hw = g_player.w * 0.5f;
    float hd = g_player.h * 0.5f;
    float foot = ry + g_physics_cfg.collision_skin;
    float head = foot + g_physics_cfg.collider_height;

    rlSetTexture(0);
    rlSetLineWidth(1.8f);

    // Collider AABB (GL_LINE_LOOP -> RL_LINES: cada par consecutivo + segmento de fechamento).
    rlBegin(RL_LINES);
    rlColor4f(0.10f, 0.95f, 1.0f, 0.95f);
    rlVertex3f(rp.x - hw, foot, rp.y - hd); rlVertex3f(rp.x + hw, foot, rp.y - hd);
    rlVertex3f(rp.x + hw, foot, rp.y - hd); rlVertex3f(rp.x + hw, foot, rp.y + hd);
    rlVertex3f(rp.x + hw, foot, rp.y + hd); rlVertex3f(rp.x - hw, foot, rp.y + hd);
    rlVertex3f(rp.x - hw, foot, rp.y + hd); rlVertex3f(rp.x - hw, foot, rp.y - hd);
    rlEnd();

    rlBegin(RL_LINES);
    rlColor4f(0.10f, 0.95f, 1.0f, 0.95f);
    rlVertex3f(rp.x - hw, head, rp.y - hd); rlVertex3f(rp.x + hw, head, rp.y - hd);
    rlVertex3f(rp.x + hw, head, rp.y - hd); rlVertex3f(rp.x + hw, head, rp.y + hd);
    rlVertex3f(rp.x + hw, head, rp.y + hd); rlVertex3f(rp.x - hw, head, rp.y + hd);
    rlVertex3f(rp.x - hw, head, rp.y + hd); rlVertex3f(rp.x - hw, head, rp.y - hd);
    rlEnd();

    rlBegin(RL_LINES);
    rlColor4f(0.10f, 0.95f, 1.0f, 0.95f);
    rlVertex3f(rp.x - hw, foot, rp.y - hd); rlVertex3f(rp.x - hw, head, rp.y - hd);
    rlVertex3f(rp.x + hw, foot, rp.y - hd); rlVertex3f(rp.x + hw, head, rp.y - hd);
    rlVertex3f(rp.x + hw, foot, rp.y + hd); rlVertex3f(rp.x + hw, head, rp.y + hd);
    rlVertex3f(rp.x - hw, foot, rp.y + hd); rlVertex3f(rp.x - hw, head, rp.y + hd);
    rlEnd();

    // Ground rays.
    for (int i = 0; i < g_physics.debug_ray_count; ++i) {
        const PhysicsRayDebug& ray = g_physics.debug_rays[(size_t)i];
        rlBegin(RL_LINES);
        if (ray.hit) rlColor4f(0.20f, 1.0f, 0.30f, 0.90f);
        else rlColor4f(1.0f, 0.20f, 0.20f, 0.90f);
        rlVertex3f(ray.from.x, ray.from.y, ray.from.z);
        rlVertex3f(ray.to.x, ray.to.y, ray.to.z);
        rlEnd();
    }

    // Ground normal.
    Vec3 n0 = {rp.x, g_player.ground_height + 0.03f, rp.y};
    Vec3 n1 = {n0.x + g_physics.ground_normal.x * 1.1f,
               n0.y + g_physics.ground_normal.y * 1.1f,
               n0.z + g_physics.ground_normal.z * 1.1f};
    rlBegin(RL_LINES);
    rlColor4f(0.30f, 0.70f, 1.0f, 1.0f);
    rlVertex3f(n0.x, n0.y, n0.z);
    rlVertex3f(n1.x, n1.y, n1.z);
    rlEnd();

    // Velocity vector.
    Vec3 v0 = {rp.x, ry + 0.90f, rp.y};
    Vec3 v1 = {
        v0.x + g_player.vel.x * 0.20f,
        v0.y + g_player.vel_y * 0.10f,
        v0.z + g_player.vel.y * 0.20f
    };
    rlBegin(RL_LINES);
    rlColor4f(1.0f, 0.85f, 0.25f, 1.0f);
    rlVertex3f(v0.x, v0.y, v0.z);
    rlVertex3f(v1.x, v1.y, v1.z);
    rlEnd();

    // Collision normal.
    if (g_physics.hit_x || g_physics.hit_z) {
        Vec3 c0 = {rp.x, foot + 0.15f, rp.y};
        Vec3 c1 = {c0.x + g_physics.collision_normal.x * 0.7f, c0.y, c0.z + g_physics.collision_normal.y * 0.7f};
        rlBegin(RL_LINES);
        rlColor4f(1.0f, 0.2f, 1.0f, 1.0f);
        rlVertex3f(c0.x, c0.y, c0.z);
        rlVertex3f(c1.x, c1.y, c1.z);
        rlEnd();
    }

    rlSetLineWidth(1.0f);
}

// O mundo inteiro, menos o ceu. Serve para os tres passes: cada parte desenha so' o
// que pertence ao passe pedido.
static void draw_world(gfx::Pass pass) {
    // O solo e' o material mais caro da tela: entre os solidos ele vem por ultimo, e o chao que a base, o rover e o
    // jogador tapam nem chega a ser calculado.
    const bool ground_last = pass == gfx::Pass::Opaque;
    if (!ground_last) terrain::draw(pass);
    objects_draw(pass);
    base_exterior_draw(pass);
    modules_draw(pass);
    campaign_props_draw(pass);
    rover::draw(pass);
    loose::draw(pass);
    base_interior_draw(pass);
    creatures_draw(pass);
    prop_statues_draw(pass);
    player_visual_draw(pass);
    drops_draw(pass);
    meteors_draw(pass);
    water_fx_draw(pass);
    selection_draw(pass);
    base_beacon_draw(pass);
    waypoint_beam_draw(pass);
    weather_draw(pass);
    if (ground_last) terrain::draw(pass);
    if (pass == gfx::Pass::Transparent && g_debug && DEBUG_DRAW_COLLISIONS) render_physics_debug_3d();
}

float g_capture_scale = 0.0f;       // resolucao da cena pedida por --scale; 0 = a do jogo

// Por nivel de qualidade grafica (GameSettings::graphics_quality): quantos milissegundos de placa o quadro
// pode gastar antes de a cena baixar de resolucao, e ate' onde ela sobe.
static gfx::Options render_options() {
    constexpr float kGpuBudget[] = {13.0f, 14.0f, 20.0f}, kMaxScale[] = {0.80f, 1.0f, 1.0f};
    const int quality = std::clamp(g_settings.graphics_quality, 0, 2);
    gfx::Options options;
    options.enabled = g_lighting.enabled;
    options.shadows = g_lighting.shadows_enabled;
    options.max_scale = kMaxScale[quality];
    options.gpu_budget_ms = kGpuBudget[quality];
    // Modo de verificacao: a mesma cena tem de sair igual em qualquer maquina.
    options.fixed_scale = game_clock_is_fixed() && g_capture_scale <= 0.0f ? 1.0f : g_capture_scale;
    options.cascades = quality == 0 ? 1 : gfx::kCascades;
    options.brightness = g_settings.brightness;
    options.bloom = g_lighting.bloom_intensity;
    options.vignette = g_lighting.vignette_intensity;
    return options;
}

// ============= Rendering =============
// render_world() loses "static" here for the same reason update_game() does just below in
// this file: win32_platform.cpp's WinMain() (the win32_platform extraction stage) calls it
// from another translation unit now, via its own forward declaration.
void render_world(int win_w, int win_h) {
    if (win_w <= 0 || win_h <= 0) return;   // minimizada: sem proporcao de tela, a projecao viraria NaN
    if (g_state == GameState::Menu) {
        ClearBackground(Color{8, 16, 29, 255});
        render_menus(win_w, win_h);
        return;
    }
    if (!g_world) return;
    // Atualizar camera (target, colisao e FOV) para o frame atual
    update_camera_for_frame();

    // Projecao perspectiva
    rlMatrixMode(RL_PROJECTION);
    rlLoadIdentity();
    float aspect = (float)win_w / (float)win_h;
    constexpr float kNearPlane = 0.1f, kFarPlane = 2200.0f;
    apply_perspective(camera_fov(), aspect, kNearPlane, kFarPlane);

    // Aplicar view matrix
    rlMatrixMode(RL_MODELVIEW);
    rlLoadIdentity();
    apply_look_at();

    Vec2 rpos = get_player_render_pos();
    float rpy = get_player_render_y();
    int player_tile_x = world_to_tile(rpos.x);
    int player_tile_z = world_to_tile(rpos.y);  // Y do 2D = Z no 3D

    // Alcance dos objetos (o solo vai ate' terrain::kHorizon). Cresce com a altitude: pedido do jogador,
    // "quero ver muito longe quando voo".
    float altitude_above_ground = std::max(0.0f, rpy - g_player.ground_height);
    float altitude_bonus = clamp01((altitude_above_ground - 8.0f) / 60.0f) * 260.0f;
    float view_radius = std::clamp(g_camera.distance * 3.8f + 55.0f + altitude_bonus, 110.0f, 380.0f);

    // Escala adaptativa (ver g_render_quality acima): checa o FPS real a cada 0.5s (nao todo
    // frame - GetFPS() ja e' uma media do raylib, checar com mais frequencia so reagiria a
    // ruido) e ajusta a escala com passos pequenos + zona morta entre os limiares de descida
    // e subida (24 vs 50) pra nao ficar oscilando o raio de visao pra frente e pra tras.
    // Com relogio de passo fixo (modo de verificacao) a escala fica parada: reagir a velocidade da
    // maquina faria a mesma cena sair com um alcance diferente em cada execucao.
    if (!game_clock_is_fixed()) g_render_quality_timer += game_frame_time();
    if (g_render_quality_timer >= 0.5f) {
        g_render_quality_timer = 0.0f;
        int fps_now = game_fps();
        if (fps_now > 0 && fps_now < 24) {
            g_render_quality = std::max(0.40f, g_render_quality - 0.10f);
        } else if (fps_now > 50) {
            g_render_quality = std::min(1.0f, g_render_quality + 0.05f);
        }
    }
    const int obj_radius = (int)(std::max(90.0f, view_radius * g_render_quality) * 0.80f);
    g_frame_terrain_horizon = terrain::kHorizon;

    float day_phase = std::fmod(g_day_time, kDayLength) / kDayLength;

    gfx::View view;
    view.width = win_w;
    view.height = win_h;
    view.eye = {g_camera.position.x, g_camera.position.y, g_camera.position.z};
    view.focus = {rpos.x, rpy, rpos.y};
    view.near_plane = kNearPlane;
    view.far_plane = kFarPlane;
    player_visual_update();
    gfx::Environment environment = lighting_environment(sky_now(day_phase, clamp01(g_atmosphere / 100.0f)), terrain::kHorizon);
    weather_light(environment);
    gfx::begin_frame(view, environment, render_options());
    // Do planeta congelado ao terraformado: o solo muda aos poucos, e nao de uma vez quando o bloco troca.
    const float thaw = 0.5f * smoothstep01(-40.0f, 15.0f, g_temperature) + 0.5f * clamp01(g_atmosphere / 70.0f);
    terrain::update(*g_world, view.eye, {g_settings.graphics_quality, thaw, vegetation::growth()});
    objects_collect(player_tile_x, player_tile_z, obj_radius);
    modules_collect();
    for (int cascade = 0; cascade < gfx::kCascades; ++cascade)
        if (gfx::begin_shadow(cascade)) draw_world(gfx::Pass::Shadow);
    gfx::begin_scene();
    gfx::begin_pass(gfx::Pass::Opaque);
    draw_world(gfx::Pass::Opaque);
    gfx::draw_sky();
    gfx::begin_pass(gfx::Pass::Transparent);
    draw_world(gfx::Pass::Transparent);

    gfx::end_frame();
    // Menu aberto nao tem HUD por baixo.
    if (!menu_covers_screen()) render_hud(win_w, win_h);

    // Linha de diagnostico de desempenho: FPS real, raio de visao/paredes, paredes desenhadas
    // neste frame e a escala adaptativa de qualidade. Foi o que identificou a causa raiz do
    // "voo infinito"/piscar do chao (custo do laco de terreno em relevo acidentado), entao vale
    // manter - mas atras do F3, nao sempre na tela. Antes ela era desenhada em TODO frame,
    // inclusive no menu principal, e o jogador reportou a tela de abertura como bug: um texto
    // amarelo de debug por cima de um plano de areia de instrumentacao esquecida.
    if (g_debug) {
        const terrain::Stats& ground = terrain::stats();
        DrawText(TextFormat("[DEBUG] FPS:%d  quality:%.2f  cena:%d%%  solo: %d blocos, %d mil triangulos, %d na fila",
                             game_fps(), g_render_quality, (int)std::lround(100.0f * gfx::scene_scale()), ground.drawn, ground.triangles / 1000, ground.waiting),
                 10, win_h - 26, 18, YELLOW);
    }

    // Overlays - Menus estilo Minecraft (Paused/Menu/Dead/Settings). Extracted verbatim to
    // ui_menu.cpp's render_menus() - see ui_menu.h for details; the build menu (g_show_build_menu)
    // and the victory/alerts/world-map overlays right after it stay inline here.
    render_menus(win_w, win_h);

    // ============= BUILD MENU =============
    // Extracted verbatim to building_interaction.cpp's render_build_menu() - see
    // building_interaction.h for details. The guard that used to wrap this block
    // ("if (g_show_build_menu && g_state == GameState::Playing)") now lives inside that
    // function instead (same pattern as render_menus() above checking g_state internally).
    render_build_menu(win_w, win_h);

    if (!g_hide_hud && g_state == GameState::Playing) ui::hud_dica_sobre_menu(win_w, win_h);

    // === MAPA GRANDE (sobreposicao) ===
    if (g_minimap.world_map_open) {
        ui::mapa_mundi_draw(win_w, win_h);
    }

    // Resetar clique do mouse no final do frame
    g_mouse_left_clicked = false;
    g_mouse_right_clicked = false;

    // SwapBuffers(hdc) removed: win32_platform.cpp's main loop wraps this call in
    // BeginDrawing()/EndDrawing(), which handles the buffer swap now.
}

// ============= Entrada =============
// O que o jogador apertou neste quadro. Todas as acoes sao lidas em todo quadro: o que foi apertado numa tela nao
// dispara na seguinte por ainda estar embaixo do dedo.
static std::array<bool, (size_t)Act::Count> g_act_prev{}, g_act_edge{};
SESSION_STATE(g_act_prev);
SESSION_STATE(g_act_edge);

static void read_presses() {
    for (size_t i = 0; i < g_act_prev.size(); ++i) g_act_edge[i] = act_pressed((Act)i, g_act_prev[i]);
}
static bool pressed(Act act) { return g_act_edge[(size_t)act]; }

// Quem recebe a entrada agora. Ao trocar, o botao que ficou apertado so' volta a valer depois de solto (actions.h).
static int input_screen() {
    if (g_state != GameState::Playing) return (int)g_state;
    constexpr int kInGame = 100;
    if (g_minimap.world_map_open) return kInGame;
    if (g_show_build_menu) return kInGame + 1;
    if (ui::campanha_escolhendo()) return kInGame + 2;
    if (campaign::in_scene()) return kInGame + 3;
    return kInGame + (rover::driving() ? 4 : 5);
}

// ---- Mapa aberto ----
static void update_world_map(float dt) {
    if (pressed(Act::Back) || pressed(Act::Pause)) g_minimap.world_map_open = false;
    if (uses_pad()) {
        ui::mapa_com_controle(dt);
        return;
    }
    const Vec2 way = act_move();
    ui::mapa_mover(way.x, -way.y, dt);

    // O clique direito remove o marcador sob o cursor (pedido do jogador). A tecla R tambem, e fora do mapa vale o centro.
    int x = 0, y = 0;
    const bool over_map = world_map_screen_to_tile(g_mouse_x, g_mouse_y, x, y);
    if (g_mouse_left_clicked && over_map) add_waypoint(x, y);
    if (g_mouse_right_clicked && over_map) remove_nearest_waypoint(x, y);
    if (pressed(Act::MapUnmark)) {
        if (over_map) remove_nearest_waypoint(x, y);
        else remove_nearest_waypoint((int)g_minimap.world_pan_x, (int)g_minimap.world_pan_y);
    }
    if (pressed(Act::MapClear)) clear_all_waypoints();
    g_mouse_left_clicked = g_mouse_right_clicked = false;
}

// ---- O corpo ----
static PlayerPhysicsInput read_body() {
    const float yaw = g_camera.yaw * (kPi / 180.0f);
    const Vec2 forward{-std::sin(yaw), -std::cos(yaw)}, right{std::cos(yaw), -std::sin(yaw)};
    const Vec2 push = act_move();

    PlayerPhysicsInput body{};
    body.move = {push.y * forward.x + push.x * right.x, push.y * forward.y + push.x * right.y};
    body.has_move = body.move.x != 0.0f || body.move.y != 0.0f;
    if (body.has_move) {
        body.move = vec2_normalize(body.move);
        body.pace = std::min(1.0f, vec2_length(push));
    }
    body.run = act_down(Act::Run);
    body.jump_held = act_down(Act::Jump);
    body.jump_pressed = body.jump_held && !g_physics.jump_was_held;
    body.jump_released = !body.jump_held && g_physics.jump_was_held;
    body.descend_held = act_down(Act::Descend);
    g_physics.jump_was_held = body.jump_held;
    return body;
}

// ---- Barra de elementos ----
static void choose_element(float dt) {
    if (ui::campanha_escolhendo()) return;      // 1, 2 e o direcional sao a resposta
    const int slot = act_hotbar();
    if (slot >= 0 && hud_elements_scroll() + slot < kElementSlotCount) {
        g_selected = kElementSlots[hud_elements_scroll() + slot];
        ui::hud_usou_barra();
    }
    static HoldRepeat back, ahead;
    SESSION_STATE(back);
    SESSION_STATE(ahead);
    const int step = (int)ahead.step(act_down(Act::NextElement), dt) - (int)back.step(act_down(Act::PrevElement), dt);
    if (step != 0) ui::trocar_elemento(step);
}

// ---- A pe' e ao volante ----
// O clique do analogico troca entre perto, normal e longe, e a camera desliza ate' la'.
static void update_camera_range(float dt) {
    constexpr std::array<float, 3> kRanges{3.2f, 4.8f, 8.0f};
    static float wanted = 0.0f;                 // 0 = ninguem pediu: fica a distancia da roda do mouse
    SESSION_STATE(wanted);
    if (pressed(Act::CameraRange)) {
        const float now = wanted > 0.0f ? wanted : g_camera.distance;
        const auto farther = std::find_if(kRanges.begin(), kRanges.end(), [now](float d) { return d > now + 0.1f; });
        wanted = std::clamp(farther == kRanges.end() ? kRanges[0] : *farther, g_camera.min_distance, g_camera.max_distance);
    }
    if (wanted <= 0.0f) return;
    g_camera.distance = anim::approach_value(g_camera.distance, wanted, 0.08f, dt);
    if (std::fabs(g_camera.distance - wanted) > 0.01f) return;
    g_camera.distance = wanted;
    wanted = 0.0f;
}

static void use_tools() {
    if (pressed(Act::Scanner)) scan_for_points_of_interest();
    if (rover::driving()) return;               // ao volante, as outras teclas sao do rover ou precisam das maos

    // So' com um modulo na mira: a tecla R solta no meio do nada nao diz coisa nenhuma.
    const bool module_ahead = g_has_target && g_target_in_range && is_module(g_world->get(g_target_x, g_target_y));
    if (pressed(Act::UpgradeModule) && module_ahead) do_rare(Act::UpgradeModule);
    for (const Act act : {Act::RepairSuit, Act::Refine, Act::MakeParts, Act::UpgradeWeapon})
        if (pressed(act)) do_rare(act);

    if (pressed(Act::SwapWeapon)) {
        if (g_inventory[(int)Block::LaserPistol] > 0) ui::alternar_arma();
        else craft_laser_pistol();
        for (const Act held : {Act::Use, Act::Aim}) act_let_go(held);   // o gatilho apertado nao passa de uma para a outra
    }
}

// ============= Update =============
// Meteoro raro com recurso coletavel - ver struct FallingMeteor acima. So 1 ativo por vez;
// dispara num intervalo aleatorio bem longo (5-15 minutos), caindo perto (nao em cima) do
// jogador. Ao pousar, larga um Cristal coletavel (ver spawn_item_drop) e um estouro de
// particulas (spawn_block_particles, ja usado pra minerar) marcando o local.
static void update_meteors(float dt) {
    static float meteor_timer = 0.0f;
    static float meteor_next = 0.0f;   // 0 = ainda nao sorteado
    SESSION_STATE(meteor_timer);
    SESSION_STATE(meteor_next);
    if (meteor_next <= 0.0f) meteor_next = 60.0f + rng_next_f01() * 120.0f;

    if (g_meteors.empty() && g_world) {
        meteor_timer += dt;
        if (meteor_timer >= meteor_next) {
            meteor_timer = 0.0f;
            meteor_next = 60.0f + rng_next_f01() * 120.0f;

            // Cai dentro do campo de visao atual da camera (pedido do jogador: "deve cair
            // quando o jogador estiver olhando") em vez de um angulo 360 totalmente aleatorio
            // - sem isso, o meteoro caia e sumia com boa chance de estar fora da tela inteira.
            // rad_yaw segue a mesma convencao de update_camera_position() (camera.cpp):
            // forward = -sin(yaw), -cos(yaw) no plano XZ.
            float rad_yaw = g_camera.yaw * (kPi / 180.0f);
            float forward_ang = std::atan2(-std::cos(rad_yaw), -std::sin(rad_yaw));
            constexpr float kMeteorViewConeRad = 50.0f * (kPi / 180.0f); // bem dentro do FOV (74 graus)

            // ZONA PROIBIDA em volta da base (pedido do jogador: "nao quero o meteorito caindo na
            // base ou muito proximo dela"). 90 tiles cobre com folga a instalacao (casca ~r22), o
            // disco achatado (r46) e a rampa de transicao (r78) - a cratera nunca encosta em nada
            // construido. Tenta varios angulos dentro do cone de visao antes de desistir: assim o
            // meteoro continua caindo quando ha area livre em vista, e simplesmente NAO cai quando o
            // jogador esta na base (o intervalo apenas reinicia e ele tenta de novo depois).
            constexpr float kMeteorBaseKeepOut2 = 90.0f * 90.0f;
            int tx = -1, tz = -1;
            for (int attempt = 0; attempt < 10; ++attempt) {
                float ang = forward_ang + (rng_next_f01() - 0.5f) * kMeteorViewConeRad;
                float dist = 15.0f + rng_next_f01() * 15.0f;
                int cx2 = world_to_tile(g_player.pos.x + std::cos(ang) * dist);
                int cz2 = world_to_tile(g_player.pos.y + std::sin(ang) * dist);
                if (!g_world->in_bounds(cx2, cz2)) continue;
                float bdx = (float)(cx2 - g_base_x), bdz = (float)(cz2 - g_base_y);
                if (bdx * bdx + bdz * bdz < kMeteorBaseKeepOut2 || campaign::reserved_ground(cx2, cz2)) continue;
                tx = cx2; tz = cz2;
                break;
            }
            if (tx >= 0) {
                FallingMeteor m;
                m.x = tile_center(tx);
                m.z = tile_center(tz);
                m.target_y = terrain_rest_y(*g_world, m.x, m.z);
                m.start_y = m.target_y + 90.0f;
                g_meteors.push_back(m);
            }
        }
    }

    for (auto it = g_meteors.begin(); it != g_meteors.end();) {
        it->t += dt;
        if (it->t >= it->duration) {
            carve_meteor_crater(*g_world, world_to_tile(it->x), world_to_tile(it->z));
            physics::explosion({it->x, it->target_y, it->z}, 16.0f, 2500.0f);
            g_surface_dirty = true;

            // FERRO, nao cristal (pedido do jogador: "o meteorito deveria deixar ferro"). Faz sentido
            // tematico - meteorito metalico e' ferro-niquel, nao gema - e resolve o gargalo real:
            // ferro e' o recurso mais exigido da campanha e o mais raro do mapa.
            spawn_item_drop(Block::Iron, it->x, it->z, it->target_y + 0.3f);
            spawn_block_particles(Block::Iron, it->x, it->z, g_world->h);
            {
                const SoundFrom here(it->x, it->z);
                play_meteor_impact_sound();
            }
            constexpr float kFelt = 40.0f;      // o mesmo alcance do tremor da camera
            rumble(Rumble::Quake, 1.0f - std::hypot(it->x - g_player.pos.x, it->z - g_player.pos.y) / kFelt);
            // Onda de choque na hora do impacto: reaproveita o efeito de poeira do pouso de
            // jetpack (ja aprovado pelo jogador), na intensidade maxima e ancorado no ponto
            // do impacto - de graca, sem sistema de particulas novo.
            g_physics.landing_dust_timer = 1.1f;
            g_physics.landing_dust_pos = {it->x, it->target_y, it->z};
            g_physics.landing_dust_intensity = 1.0f;
            ui::avisar("Meteoro por perto. Há ferro na cratera.");
            it = g_meteors.erase(it);
        } else {
            ++it;
        }
    }
}

// ------------- Telas e atalhos -------------
// Os dois primeiros rodam antes das telas: com o mapa ou a pausa abertos, continuam.
static void update_player_notices(float dt) {
    update_collect_popups(dt);
    update_onboarding(dt);
    update_map_tick(dt);
}

static void update_world_upkeep(float dt) {
    update_water_flow(*g_world, dt);

    g_stats_timer += dt;
    if (g_stats_timer >= 2.0f || g_surface_dirty) {
        g_stats_timer = 0.0f;
        g_surface_dirty = false;
        recompute_terraform_score(*g_world);
    }
}

struct FunctionKeys {
    bool f3, f4, f6, f7;
};

// Uma vez por quadro, em qualquer tela: e' aqui que o "apertou agora" de cada uma se renova.
static FunctionKeys read_function_keys() {
    const bool f3 = key_pressed(KEY_F3, g_prev_f3);
    const bool f4 = key_pressed(KEY_F4, g_prev_f4);
    const bool f6 = key_pressed(KEY_F6, g_prev_f6);
    const bool f7 = key_pressed(KEY_F7, g_prev_f7);
    return {f3, f4, f6, f7};
}

// Mapa, menus, pausa e construcao. true = a tela ficou com o quadro e o jogo nao anda.
static bool update_screens(bool f3_pressed, float dt) {
    if (pressed(Act::Map) && g_state == GameState::Playing) {
        if (g_minimap.world_map_open) g_minimap.world_map_open = false;
        else ui::mapa_abrir();
    }
    if (g_minimap.world_map_open && g_state == GameState::Playing) {
        update_world_map(dt);
        return true;    // com o mapa aberto o jogador fica parado
    }

    // F3 alterna entre modos de debug: normal -> basico -> luzes do quadro -> normal
    if (f3_pressed) {
        if (g_debug_lights) {
            g_debug_lights = false;
        } else {
            g_debug_lights = g_debug;
            g_debug = !g_debug;
        }
    }

    if (update_menu_input(dt)) return true;

    if (pressed(Act::Pause)) {
        if (g_show_build_menu) g_show_build_menu = false;
        else g_state = GameState::Paused;
        return true;
    }

    // No controle o mesmo botao mergulha, e no voo desce.
    const bool descending = uses_pad() && (g_physics.in_water || g_physics.flight.airborne) && !rover::driving();
    if (pressed(Act::Build) && !descending && !campaign::in_scene()) {
        g_show_build_menu = !g_show_build_menu;
        if (g_show_build_menu) {
            g_build_menu_selection = 0;
            if (!g_onboarding.shown_first_build_menu) {
                show_tip("{confirmar}", "<Construir (W/S escolhem)|Construir   {escolher} Escolher>", g_onboarding.shown_first_build_menu);
            }
        }
        return true;
    }

    return update_build_menu_input();
}

// true = o atalho gastou o quadro.
static bool update_shortcuts(const FunctionKeys& keys) {
    if (pressed(Act::Recall)) {
        do_rare(Act::Recall);
        return true;
    }

    if (keys.f7) {
        reload_physics_config();
        reload_terrain_config();
        reload_sky_config();
        reload_camera_config();
        reload_mining_config();
        reload_player_visual_config();
        reset_player_physics_runtime(false);
    }

    if (keys.f6) {
        build_physics_test_map(*g_world);
        return true;
    }
    return false;
}

// ------------- Mundo (uma vez por quadro) -------------
static void update_world_systems(float dt) {
    update_modules(*g_world, dt);
    rare_actions_update(dt);
    weather_update(dt);
    vegetation::update(dt);
}

static void update_world_actors(float dt) {
    update_meteors(dt);
    update_creatures(dt);
}

// ------------- Jogador -------------
struct PlayerMove {
    PlayerPhysicsInput body;
    bool enter_or_exit;     // o aperto que o rover nao gastou: vale para as portas
};

static PlayerMove move_player(float dt) {
    choose_element(dt);
    update_camera_range(dt);
    pad_camera_update(dt);
    aim_camera_update(dt);     // tambem ao volante: e' ele que baixa a arma de quem entrou mirando

    const PlayerPhysicsInput body = read_body();
    if (!rover::driving()) step_player_physics(body, dt);
    bool enter_or_exit = pressed(Act::EnterExit);
    if (rover::update(*g_world, dt, enter_or_exit)) enter_or_exit = false;
    return {body, enter_or_exit};
}

// Depois do passo: tremor, controle e a passada do boneco.
static void animate_player(const PlayerPhysicsInput& body, float dt) {
    const bool has_input = body.has_move && !rover::driving();

    g_physics.landing_dust_timer = std::max(0.0f, g_physics.landing_dust_timer - dt);
    camera_shake_update(dt);
    if (g_player.jetpack_active) rumble(Rumble::Jet);

    ui::mostrador_teclas();

    g_player.anim_frame += dt;
    g_player.is_moving = vec2_length(g_player.vel) > 0.15f;
    if (g_player.is_moving) g_player.walk_timer += dt * (body.run ? 1.5f : 1.0f) * body.pace;
    else g_player.walk_timer *= 0.9f;

    // A passada so' com comando de movimento e no chao: deslizando no gelo, voando ou nadando as pernas
    // nao andam. Suavizada para nao travarem de repente.
    bool grounded_for_walk = g_player.on_ground && !g_player.jetpack_active && !g_physics.in_water;
    float walk_blend_target = (has_input && g_player.is_moving && grounded_for_walk) ? 1.0f : 0.0f;
    float walk_blend_rate = 9.0f * dt;
    if (g_player.walk_blend < walk_blend_target) g_player.walk_blend = std::min(walk_blend_target, g_player.walk_blend + walk_blend_rate);
    else g_player.walk_blend = std::max(walk_blend_target, g_player.walk_blend - walk_blend_rate);
}

// O frio nao mata, o traje e' selado: morre-se de lava, falta de ar ou sede.
static constexpr float kDamageDelay = 15.0f;    // segundos sem ar ou agua antes do dano

struct Deprivation {
    float dehydration = 0.0f, suffocation = 0.0f;   // segundos sem agua e sem oxigenio
    float tick = 0.0f;                              // o dano vem de segundo em segundo
};

// So' se recupera reparando.
static void wear_suit(float dt) {
    constexpr float kSuitDecayPerMin = 2.5f;
    if (!player_in_base_complex() && !rover::has_air()) {
        g_suit_integrity = std::max(0.0f, g_suit_integrity - kSuitDecayPerMin / 60.0f * dt);
    }
}

// Precisa estar junto do chao: voar por cima de lava nao queima.
static bool standing_in_lava() {
    const int tx = world_to_tile(g_player.pos.x);
    const int tz = world_to_tile(g_player.pos.y);
    if (!g_world->in_bounds(tx, tz) || g_world->get_ground(tx, tz) != Block::Lava) return false;
    const float surface = terrain_surface_y(*g_world, g_player.pos.x, g_player.pos.y);
    return g_player.pos_y <= surface + 1.2f;
}

// Dano continuo, sem carencia: atravessar um riacho estreito da', ficar parado mata.
static void burn_in_lava(float dt) {
    static float lava_burn_accum = 0.0f;   // fracao de HP acumulada (dano e' int)
    static float lava_warn_timer = 0.0f;
    SESSION_STATE(lava_burn_accum);
    SESSION_STATE(lava_warn_timer);
    lava_warn_timer = std::max(0.0f, lava_warn_timer - dt);

    if (!standing_in_lava() || rover::takes_heat(dt)) {
        lava_burn_accum = 0.0f;
        return;
    }
    const float through = campaign::lava_shield();      // o traje termico segura a maior parte
    lava_burn_accum += 12.0f * through * dt;
    g_suit_integrity = std::max(0.0f, g_suit_integrity - 6.0f * through * dt);
    int whole = (int)lava_burn_accum;
    if (whole > 0) {
        lava_burn_accum -= (float)whole;
        g_player.hp = std::max(0, g_player.hp - whole);
    }
    if (lava_warn_timer <= 0.0f) {
        ui::avisar("Lava! Saia daí.", ui::TipoAviso::Critico);
        lava_warn_timer = 1.0f;
    }
    if (g_player.hp <= 0) {
        player_died(DeathCause::Lava);
        lava_burn_accum = 0.0f;
    }
}

// true = o golpe matou.
static bool hurt(int damage, DeathCause cause) {
    g_player.hp = std::max(0, g_player.hp - damage);
    if (g_player.hp > 0) return false;
    player_died(cause);
    return true;
}

// false = morreu de falta de ar ou de sede, e o quadro acaba ali.
static bool starve(Deprivation& lack, float dt) {
    if (g_water_res <= 0.0f) lack.dehydration += dt;
    else lack.dehydration = 0.0f;

    if (g_oxygen <= 0.0f && !rover::has_air()) lack.suffocation += dt;
    else lack.suffocation = 0.0f;

    lack.tick += dt;
    if (lack.tick < 1.0f) return true;
    lack.tick = 0.0f;
    if (lack.suffocation > kDamageDelay && hurt(10, DeathCause::Oxygen)) return false;
    if (lack.dehydration > kDamageDelay && hurt(8, DeathCause::Thirst)) return false;
    return true;
}

static void pulse_low_air(float dt) {
    constexpr float kLowAir = 15.0f, kLowAirBeat = 2.0f;
    static float low_air_beat = 0.0f;
    SESSION_STATE(low_air_beat);
    low_air_beat = g_oxygen < kLowAir && !rover::has_air() ? low_air_beat - dt : 0.0f;
    if (low_air_beat < 0.0f) {
        rumble(Rumble::LowAir);
        low_air_beat = kLowAirBeat;
    }
}

static void warn_air_running_out() {
    ui::avisar("Oxigênio acabando. A base está a " +
               std::to_string((int)std::hypot(tile_center(g_base_x) - g_player.pos.x, tile_center(g_base_y) - g_player.pos.y)) +
               " m.", ui::TipoAviso::Critico);
    // Primeiro a dica de voltar; na vez seguinte, a de nao depender da base.
    if (!g_onboarding.shown_return_to_base) {
        show_tip("{base}", "<Voltar à base para respirar|Segure e escolha Voltar à base>", g_onboarding.shown_return_to_base);
    } else if (!g_onboarding.shown_low_oxygen) {
        show_tip("{construir}", "Um Gerador de oxigênio te deixa ir longe", g_onboarding.shown_low_oxygen);
    }
}

// Um aviso de recurso por vez, o mais urgente.
static void warn_shortage(const Deprivation& lack) {
    const bool refilling = rover::has_air();
    if (g_oxygen <= 0.0f && !refilling && lack.suffocation < kDamageDelay) {
        int seconds_left = (int)(kDamageDelay - lack.suffocation);
        ui::avisar("Sem oxigênio! Dano em " + std::to_string(seconds_left) + " s.", ui::TipoAviso::Critico);
    } else if (g_water_res <= 0.0f && lack.dehydration < kDamageDelay) {
        int seconds_left = (int)(kDamageDelay - lack.dehydration);
        ui::avisar("Sem água! Dano em " + std::to_string(seconds_left) + " s.", ui::TipoAviso::Critico);
    } else if (g_oxygen < 15.0f && g_oxygen > 0.0f && !refilling) {
        warn_air_running_out();
    } else if (g_water_res < 15.0f && g_water_res > 0.0f) {
        ui::avisar("Pouca água. Construa um Extrator de água.", ui::TipoAviso::Aviso);
        if (!g_onboarding.shown_low_water) {
            show_tip("{usar}", "Quebre gelo para ter água", g_onboarding.shown_low_water);
        }
    }
}

static void update_warnings(const Deprivation& lack, float dt) {
    static float warn_timer = 0.0f;
    SESSION_STATE(warn_timer);
    warn_timer += dt;
    if (warn_timer < 5.0f) return;
    warn_timer = 0.0f;

    // Ao volante, F conserta o casco.
    if (g_suit_integrity <= 30.0f && !rover::driving()) {
        ui::avisar("Traje danificado. <Aperte F para reparar.|Segure {roda} e escolha Reparar o traje.>", ui::TipoAviso::Aviso);
    }
    warn_shortage(lack);
}

// false = morreu, e o quadro acaba ali.
static bool update_survival(float dt) {
    static Deprivation lack;
    SESSION_STATE(lack);
    wear_suit(dt);
    burn_in_lava(dt);
    if (!starve(lack, dt)) return false;
    pulse_low_air(dt);
    update_warnings(lack, dt);
    return true;
}

// Camera follow sincronizado com interpolacao da fisica.
static void follow_player(float dt) {
    float cam_speed = 6.0f;
    Vec2 render_pos = get_player_render_pos();
    g_cam_pos.x = approach(g_cam_pos.x, render_pos.x, cam_speed * dt * std::fabs(render_pos.x - g_cam_pos.x) + 0.5f * dt);
    g_cam_pos.y = approach(g_cam_pos.y, render_pos.y, cam_speed * dt * std::fabs(render_pos.y - g_cam_pos.y) + 0.5f * dt);
}

static void use_hands(bool enter_or_exit, float dt) {
    update_mining_and_placement(dt);
    interiors_update(enter_or_exit);
    use_tools();        // depois da mira: aprimorar, refinar e fabricar olham o alvo deste quadro
}

// A ordem entre as chamadas de mundo e de jogador importa: criaturas e meteoros agem sobre o jogador
// depois que ele andou e antes da sobrevivencia cobrar o quadro.
void update_game(float dt) {
    actions_update(input_screen(), dt);
    menu_pad_news();
    laser_trigger_frame();
    rumble_update(dt);
    if (g_state == GameState::Menu) {
        update_menu_input(dt);
        return;
    }
    if (!g_world) return;

    update_player_notices(dt);                          // jogador
    update_world_upkeep(dt);                            // mundo
    ui::roda_atualizar(dt);
    read_presses();
    const FunctionKeys keys = read_function_keys();
    if (update_screens(keys.f3, dt)) return;

    animation_clock_advance(dt);
    if (campaign::update(dt)) {          // cena: o jogador e a base param; o ceu, a chuva e o verde seguem
        advance_day(dt);
        weather_update(dt);
        vegetation::update(dt);
        return;
    }
    if (update_shortcuts(keys)) return;

    update_world_systems(dt);                           // mundo
    const PlayerMove move = move_player(dt);            // jogador
    loose::update(*g_world, dt);                        // mundo
    animate_player(move.body, dt);                      // jogador
    update_world_actors(dt);                            // mundo
    if (!update_survival(dt)) return;                   // jogador, daqui ao fim
    follow_player(dt);
    use_hands(move.enter_or_exit, dt);

    // Depuracao: distribuicao geologica no mapa.
    if (keys.f4) {
        g_geo_debug_mode = (g_geo_debug_mode + 1) % kGeoDebugModeCount;
    }
}

// ============= Window Procedure / WinMain =============
// g_last_mouse_x/g_last_mouse_y/g_mouse_captured, setup_opengl(), WindowProc(), and
// WinMain() all moved to win32_platform.h/.cpp (verbatim) - the win32_platform extraction
// stage, the LAST stage of this whole refactor. win32_platform.h declara render_world()/
// update_game() acima para quem roda o laco (o jogo, o modo de verificacao e os testes).
