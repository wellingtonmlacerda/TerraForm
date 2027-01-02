#include "verify_mode.h"

#include "app_options.h"
#include "camera.h"
#include "ui/hud.h"
#include "game_clock.h"
#include "game_state.h"
#include "gfx/gfx.h"
#include "gfx/invalid_pixels.h"
#include "input.h"
#include "math_core.h"
#include "player_physics.h"
#include "raylib_platform.h"
#include "save_load.h"
#include "session_state.h"
#include "terrain/cpu_clock.h"
#include "terrain/terrain.h"
#include "ui_hud.h"
#include "user_paths.h"
#include "verify_scenes.h"
#include "version.h"
#include "win32_platform.h"
#include "world.h"
#include "world_slots.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

// A raylib nao expoe estas duas. Declaradas a mao porque <GL/gl.h> exige <windows.h>, que colide com
// raylib.h (ver user_paths.h).
#ifdef _WIN32
#define VERIFY_GL_IMPORT extern "C" __declspec(dllimport)
#define VERIFY_GL_CALL __stdcall
#else
#define VERIFY_GL_IMPORT extern "C"
#define VERIFY_GL_CALL
#endif
VERIFY_GL_IMPORT void VERIFY_GL_CALL glFinish();
VERIFY_GL_IMPORT const unsigned char* VERIFY_GL_CALL glGetString(unsigned int name);
static constexpr unsigned kGlRenderer = 0x1F01;
static constexpr unsigned kGlVersion = 0x1F02;

extern int g_mouse_x;
extern int g_mouse_y;
extern float g_capture_scale;       // main.cpp

namespace {

constexpr float kStepSeconds = 1.0f / 60.0f;
constexpr int kMeasuredFrames = 120;

// Uma cena lenta demais (o mapa-mundi custa segundos por quadro) para de ser medida quando estoura
// este tempo, desde que ja tenha o minimo de quadros para as estatisticas dizerem algo.
constexpr double kMeasureBudgetMs = 6000.0;
constexpr int kMinMeasuredFrames = 5;

// Mundo com lago, montanha, areia e vulcao todos perto da base.
constexpr unsigned kDefaultSeed = 42;

// Uma cena que ainda nao ficou pronta depois disto nao vai ficar (10 s de jogo).
constexpr int kMaxWarmupSteps = 600;

using Clock = std::chrono::steady_clock;

double elapsed_ms(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<double, std::milli>(to - from).count();
}

struct FrameStats {
    double mean = 0.0, min = 0.0, p50 = 0.0, p95 = 0.0, max = 0.0;
};

FrameStats summarize(std::vector<double> samples) {
    std::sort(samples.begin(), samples.end());
    auto percentile = [&](double p) { return samples[(size_t)(p * (double)(samples.size() - 1) + 0.5)]; };
    double sum = 0.0;
    for (double sample : samples) sum += sample;
    return {sum / (double)samples.size(), samples.front(), percentile(0.50), percentile(0.95), samples.back()};
}

struct SceneResult {
    std::string name;
    std::string error;      // vazio = deu certo
    int warmup_steps = 0;
    int measured_frames = 0;
    FrameStats cpu;         // simular + montar e enviar os comandos
    FrameStats total;       // idem + esperar a GPU terminar
    FrameStats jump;        // so' em cena com percurso: quanto cada quadro difere do anterior (0 a 255)
    double worst_jump = 0;  // o maior salto isolado, em vezes a diferenca dos quadros vizinhos (1 = nenhum)
    gfx::Timings gfx{};     // parcelas do motor de desenho, em mediana por quadro
    terrain::Cost ground{};
    struct Plants { double gpu_without = 0.0, gpu_with = 0.0, cpu_without = 0.0, cpu_with = 0.0; int triangles = 0; } plants;    // ms por quadro
    // Soma dos quadros conferidos: a foto, o percurso e a varredura. Diferente de zero, a cena falhou.
    struct Invalid { int frames = 0, bad_frames = 0, nan = 0, infinite = 0, negative = 0, first_frame = -1, x = -1, y = -1; float brightest = 0.0f; } invalid;
    int invalid_pixels() const { return invalid.nan + invalid.infinite + invalid.negative; }
    int black_square = 0;   // so' em varredura: lado, em pixels, do maior quadrado preto visto na tela
    // So' na cena que estraga pixels de proposito: o que sobrou de cada caso na tela. Largura e altura sao as da area
    // que mudou em volta.
    struct Stained { std::string name; int pixels = 0, changed = 0, width = 0, height = 0, black_square = 0; };
    std::vector<Stained> stained;
    int stained_screens() const {
        return (int)std::count_if(stained.begin(), stained.end(), [](const Stained& s) { return s.changed > 0; });
    }
};

// De onde vem o mundo de cada cena: copia de um mundo recem-gerado, ou o save de --load.
struct WorldSource {
    std::unique_ptr<World> generated;
    std::string save_path;
    double generation_ms = 0.0;
};

void enter_world(const WorldSource& source) {
    if (source.generated) {
        start_world_from_copy(*source.generated);
    } else {
        reset_transient_session_state();
        if (!load_game(source.save_path.c_str())) throw SceneError("nao foi possivel abrir o save");
        g_state = GameState::Playing;
    }

    // Avisos de abertura e dicas de primeiro contato tampariam a cena que interessa.
    ui::hud_reiniciar();
    g_onboarding = OnboardingState{true, true, true, true, true, true, true, true, true, true};
}

void simulate_step(const VerifyScene& scene, float seconds = kStepSeconds) {
    game_clock_advance();
    if (scene.step) scene.step();
    // No jogo quem copia o mouse para estas globais e' process_input_events(), que aqui nao roda.
    const Vec2 mouse = mouse_position();
    g_mouse_x = (int)mouse.x;
    g_mouse_y = (int)mouse.y;
    update_game(seconds);
}

void draw_frame(const AppOptions& options) {
    BeginDrawing();
    render_world(options.width, options.height);
    rlDrawRenderBatchActive();
}

void save_screenshot(const AppOptions& options, const std::string& path) {
    Image image{};
    image.data = rlReadScreenPixels(options.width, options.height);
    image.width = options.width;
    image.height = options.height;
    image.mipmaps = 1;
    image.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
    const bool saved = image.data && ExportImage(image, path.c_str());
    UnloadImage(image);
    if (!saved) throw SceneError("nao foi possivel gravar " + path);
}

// Confere a cena em HDR do quadro recem-desenhado, antes de EndDrawing(). Falso = tem pixel invalido.
bool inspect_frame(const VerifyScene& scene, SceneResult& result) {
    if (!scene.in_world) return true;       // tela sem mundo: o alvo guarda o quadro da cena anterior
    const gfx::InvalidPixels found = gfx::invalid_pixels();
    SceneResult::Invalid& sum = result.invalid;
    const int frame = sum.frames++;
    sum.brightest = std::max(sum.brightest, found.brightest);
    if (found.total() == 0) return true;
    ++sum.bad_frames;
    sum.nan += found.nan;
    sum.infinite += found.infinite;
    sum.negative += found.negative;
    if (sum.first_frame < 0) {
        sum.first_frame = frame;
        sum.x = found.x;
        sum.y = found.y;
    }
    return false;
}

// Leva a cena ao ponto; `capture` grava a foto dela e confere os pixels.
void warm_up(const VerifyScene& scene, const AppOptions& options, SceneResult& result, bool capture) {
    for (;;) {
        simulate_step(scene);
        draw_frame(options);
        ++result.warmup_steps;

        const bool ready = result.warmup_steps >= scene.warmup_steps && terrain::stats().waiting == 0 &&
                           (!scene.ready || scene.ready());
        if (ready && capture) {
            save_screenshot(options, options.out_dir + scene.name + ".png");
            inspect_frame(scene, result);
        }
        EndDrawing();
        gfx::limit_queue();
        if (ready) return;
        if (result.warmup_steps >= kMaxWarmupSteps) throw SceneError("a cena nao ficou pronta a tempo");
    }
}

struct Timing {
    FrameStats cpu, total;
    int frames = 0;
};

Timing time_frames(const VerifyScene& scene, const AppOptions& options, int frames, Clock::time_point deadline) {
    std::vector<double> cpu, total;
    for (int i = 0; i < frames && (i < kMinMeasuredFrames || Clock::now() < deadline); ++i) {
        const auto start = Clock::now();
        simulate_step(scene);
        draw_frame(options);
        const auto submitted = Clock::now();
        glFinish();
        const auto finished = Clock::now();
        EndDrawing();   // fora da medida: a troca de quadro espera o compositor do Windows
        cpu.push_back(elapsed_ms(start, submitted));
        total.push_back(elapsed_ms(start, finished));
    }
    return {summarize(cpu), summarize(total), (int)total.size()};
}

// Tela reduzida a blocos de 8x8 pixels, em luminancia: basta para ver o que pisca ou salta.
constexpr int kCell = 8;
std::vector<float> small_frame(const AppOptions& options) {
    unsigned char* pixels = rlReadScreenPixels(options.width, options.height);
    const int columns = options.width / kCell, rows = options.height / kCell;
    std::vector<float> small((size_t)columns * (size_t)rows, 0.0f);
    for (int y = 0; y < rows * kCell; ++y) {
        for (int x = 0; x < columns * kCell; ++x) {
            const unsigned char* p = pixels + ((size_t)y * (size_t)options.width + (size_t)x) * 4;
            small[(size_t)(y / kCell) * (size_t)columns + (size_t)(x / kCell)] += (0.30f * p[0] + 0.59f * p[1] + 0.11f * p[2]) / (kCell * kCell);
        }
    }
    MemFree(pixels);
    return small;
}

// Percurso da cena: compara cada quadro com o anterior. Troca de nivel ou solo que pisca aparece como um
// quadro muito mais diferente que os vizinhos. Grava uma imagem a cada dez avos do caminho.
void film(const VerifyScene& scene, const AppOptions& options, SceneResult& result) {
    std::vector<double> jumps;
    std::vector<float> previous;
    for (int frame = 0; frame < scene.film_frames; ++frame) {
        simulate_step(scene);
        draw_frame(options);
        std::vector<float> now = small_frame(options);
        if (frame % (scene.film_frames / 10) == 0)
            save_screenshot(options, options.out_dir + scene.name + "_" + std::to_string(frame) + ".png");
        inspect_frame(scene, result);
        EndDrawing();
        if (!previous.empty()) {
            double sum = 0.0;
            for (size_t i = 0; i < now.size(); ++i) sum += std::abs(now[i] - previous[i]);
            jumps.push_back(sum / (double)now.size());
        }
        previous = std::move(now);
    }
    result.jump = summarize(jumps);
    // O chao passa mais depressa perto de uma pedra ou numa descida; salto e' o quadro que destoa dos dois ao lado.
    for (size_t i = 1; i + 1 < jumps.size(); ++i)
        result.worst_jump = std::max(result.worst_jump, jumps[i] / std::max(0.05, std::max(jumps[i - 1], jumps[i + 1])));
}

// Lado, em pixels, do maior quadrado preto da tela. Nem a noite tem um grande: o que cobre a tela de preto, seja
// qual for a causa, aparece aqui.
int largest_black_square(const AppOptions& options) {
    const std::vector<float> cells = small_frame(options);
    const size_t columns = (size_t)(options.width / kCell);
    std::vector<int> above(columns + 1, 0), row(columns + 1, 0);      // lado do quadrado que acaba em cada bloco
    int largest = 0;
    for (size_t i = 0; i < cells.size(); ++i) {
        const size_t x = i % columns + 1;
        if (x == 1) std::swap(above, row);
        row[x] = cells[i] > 1.5f ? 0 : 1 + std::min({above[x - 1], above[x], x > 1 ? row[x - 1] : 0});
        largest = std::max(largest, row[x]);
    }
    return largest * kCell;
}

// Muitos quadros de perto. Grava os primeiros que tiverem pixel invalido ou um quadrado preto, com o numero do quadro
// no nome, e uma imagem a cada dez avos da varredura, para conferir que ela passa por onde devia.
void sweep(const VerifyScene& scene, const AppOptions& options, SceneResult& result) {
    constexpr int kPictures = 12, kBlackBox = 96;
    int black_boxes = 0;
    for (int frame = 0; frame < scene.sweep_frames; ++frame) {
        scene.sweep(frame);
        simulate_step(scene);
        draw_frame(options);
        const bool clean = inspect_frame(scene, result);
        const int black = largest_black_square(options);
        result.black_square = std::max(result.black_square, black);
        const std::string picture = options.out_dir + scene.name + "_" + std::to_string(frame);
        if (!clean && result.invalid.bad_frames <= kPictures) {
            save_screenshot(options, picture + "_invalido.png");
            std::printf("%s quadro %d: %d pixels invalidos ate' aqui, quadrado preto de %d\n", scene.name, frame, result.invalid_pixels(), black);
        } else if (clean && black >= kBlackBox && ++black_boxes <= kPictures) {
            save_screenshot(options, picture + "_preto.png");
            std::printf("%s quadro %d: quadrado preto de %d sem pixel invalido\n", scene.name, frame, black);
        } else if (frame % (scene.sweep_frames / 10) == 0) {
            save_screenshot(options, picture + ".png");
        }
        EndDrawing();
    }
}

std::vector<unsigned char> screen_pixels(const AppOptions& options) {
    unsigned char* pixels = rlReadScreenPixels(options.width, options.height);
    std::vector<unsigned char> copy(pixels, pixels + (size_t)options.width * (size_t)options.height * 4);
    MemFree(pixels);
    return copy;
}

// O mesmo quadro com e sem pixels estragados. Longe deles nada pode mudar; em cima, o pos poe a cor do vizinho, que so'
// destoa muito se for um ponto preto ou estourado.
void stain(const VerifyScene& scene, const AppOptions& options, SceneResult& result) {
    struct Case { const char* name; uint16_t half; int side; size_t places; };
    constexpr Case kCases[] = {{"nan_um_so", gfx::kHalfNan, 1, 1},
                               {"nan", gfx::kHalfNan, 1, 9},          {"nan_3x3", gfx::kHalfNan, 3, 9},
                               {"infinito", gfx::kHalfInfinite, 1, 9}, {"infinito_3x3", gfx::kHalfInfinite, 3, 9},
                               {"menos_infinito", gfx::kHalfMinusInfinite, 1, 9}, {"menos_infinito_3x3", gfx::kHalfMinusInfinite, 3, 9},
                               {"negativo", gfx::kHalfNegative, 1, 9}, {"negativo_3x3", gfx::kHalfNegative, 3, 9}};
    // Os quatro primeiros sao os da foto do defeito; os demais, ceu, chao e cantos.
    constexpr Vec2 kPlaces[9] = {{0.550f, 0.563f}, {0.417f, 0.622f}, {0.517f, 0.622f}, {0.483f, 0.711f}, {0.250f, 0.150f},
                                 {0.800f, 0.850f}, {0.750f, 0.450f}, {0.0f, 0.0f}, {1.0f, 1.0f}};
    constexpr int kNear = 16, kFarTolerance = 4, kNearTolerance = 64;       // o antisserrilhado procura ao longo da borda
    const float scale = options.scale_percent ? (float)options.scale_percent / 100.0f : 1.0f;
    const int width = (int)((float)options.width * scale), height = (int)((float)options.height * scale);
    for (const Case& test : kCases) {
        std::vector<gfx::BadPixel> bad;
        for (size_t i = 0; i < test.places; ++i)
            for (int cell = 0; cell < test.side * test.side; ++cell)
                bad.push_back({std::min((int)(kPlaces[i].x * (float)(width - test.side)) + cell % test.side, width - 1),
                               std::min((int)(kPlaces[i].y * (float)(height - test.side)) + cell / test.side, height - 1), test.half});

        draw_frame(options);
        gfx::redraw_with({});
        const std::vector<unsigned char> clean = screen_pixels(options);
        gfx::redraw_with(bad);
        const std::vector<unsigned char> dirty = screen_pixels(options);
        save_screenshot(options, options.out_dir + scene.name + "_" + test.name + ".png");

        SceneResult::Stained found{test.name, (int)bad.size()};
        found.black_square = largest_black_square(options);
        EndDrawing();
        int left = options.width, right = -1, top = options.height, bottom = -1;
        for (int y = 0; y < options.height; ++y) {
            for (int x = 0; x < options.width; ++x) {
                const size_t at = ((size_t)y * (size_t)options.width + (size_t)x) * 4;
                int difference = 0;
                for (size_t channel = 0; channel < 3; ++channel)
                    difference = std::max(difference, std::abs((int)dirty[at + channel] - (int)clean[at + channel]));
                if (difference <= kFarTolerance) continue;
                const bool near_bad = std::any_of(bad.begin(), bad.end(), [&](const gfx::BadPixel& pixel) {
                    return std::abs((float)x - (float)pixel.x / scale) <= (float)kNear && std::abs((float)y - (float)pixel.y / scale) <= (float)kNear;
                });
                if (near_bad && difference <= kNearTolerance) continue;
                ++found.changed;
                left = std::min(left, x);
                right = std::max(right, x);
                top = std::min(top, y);
                bottom = std::max(bottom, y);
            }
        }
        if (found.changed) {
            found.width = right - left + 1;
            found.height = bottom - top + 1;
        }
        result.stained.push_back(found);
    }
}

void measure(const VerifyScene& scene, const AppOptions& options, SceneResult& result) {
    const auto deadline = Clock::now() + std::chrono::milliseconds((int)kMeasureBudgetMs);
    gfx::take_timings();    // descarta as do aquecimento
    terrain::take_cost();
    const Timing steady = time_frames(scene, options, kMeasuredFrames, deadline);
    result.gfx = gfx::take_timings();
    result.ground = terrain::take_cost();
    result.cpu = steady.cpu;
    result.total = steady.total;
    result.measured_frames = steady.frames;
}

// Quanto a vegetacao custa: com e sem ela, intercalado, na mesma cena. Outro programa usando a placa atrasa o
// quadro, nunca adianta: na GPU vale o quadro mais rapido de cada lado. Na CPU vale a rodada mais rapida, pela media
// dos quadros dela, porque a escolha das plantas so' e' refeita em alguns.
void measure_plants(const VerifyScene& scene, const AppOptions& options, SceneResult& result) {
    constexpr int kPairs = 14, kSettle = 4, kFrames = 8;
    result.plants.triangles = terrain::stats().plant_triangles;
    if (!result.plants.triangles) return;
    const auto no_deadline = Clock::now() + std::chrono::minutes(5);
    std::vector<double> gpu[2], cpu[2];
    for (int pair = 0; pair < kPairs; ++pair) {
        for (const int shown : {pair % 2, 1 - pair % 2}) {
            terrain::show_plants(shown == 1);
            time_frames(scene, options, kSettle, no_deadline);
            gfx::take_timings();
            double sum = 0.0;
            for (int frame = 0; frame < kFrames; ++frame) {
                sum += time_frames(scene, options, 1, no_deadline).cpu.mean;
                const gfx::Timings timings = gfx::take_timings();
                if (timings.scene_gpu > 0.0 && timings.shadow_gpu > 0.0) gpu[shown].push_back(timings.scene_gpu + timings.shadow_gpu);
            }
            cpu[shown].push_back(sum/kFrames);
        }
    }
    terrain::show_plants(true);
    if (gpu[0].empty() || gpu[1].empty()) return;
    result.plants.gpu_without = summarize(gpu[0]).min;
    result.plants.gpu_with = summarize(gpu[1]).min;
    result.plants.cpu_without = summarize(cpu[0]).min;
    result.plants.cpu_with = summarize(cpu[1]).min;
}

void open_scene(const VerifyScene& scene, const WorldSource& source, const AppOptions& options) {
    session_state_restore();
    input_simulation_start();
    simulate_mouse_position(options.width * 0.5f, 0.0f);   // no alto da tela, onde nao mira em nada
    game_clock_use_fixed_step(kStepSeconds);
    if (scene.in_world) {
        enter_world(source);
    } else {
        delete g_world;
        g_world = nullptr;
    }
    scene.prepare();
}

SceneResult run_scene(const VerifyScene& scene, const WorldSource& source, const AppOptions& options) {
    SceneResult result;
    result.name = scene.name;
    try {
        open_scene(scene, source, options);
        warm_up(scene, options, result, true);
        if (scene.film_frames) film(scene, options, result);
        if (scene.sweep_frames) {
            sweep(scene, options, result);
        } else if (scene.stain) {
            stain(scene, options, result);
        } else {
            measure(scene, options, result);
            measure_plants(scene, options, result);
        }
    } catch (const SceneError& error) {
        result.error = error.what();
    }
    return result;
}

// ============= --bench =============
// A cena rodando como em jogo: relogio real, resolucao dinamica, sem esperar a placa a cada quadro. Vsync
// desligado para a conta passar da frequencia do monitor.
constexpr double kBenchSettleSeconds = 4.0, kBenchSeconds = 10.0;

struct BenchResult {
    std::string name, error;
    double fps = 0.0, p50 = 0.0, p95 = 0.0, p99 = 0.0, max = 0.0;    // ms entre uma troca de quadro e a seguinte
    double scale = 0.0;                                             // media
    double update_cpu = 0.0, draw_cpu = 0.0, swap = 0.0;            // medianas: processador; na troca, relogio
    gfx::Timings gfx{};
    terrain::Cost ground{};
};

double median(std::vector<double> samples) { return summarize(std::move(samples)).p50; }

BenchResult bench_scene(const VerifyScene& scene, const WorldSource& source, const AppOptions& options) {
    BenchResult result;
    result.name = scene.name;
    try {
        open_scene(scene, source, options);
        SceneResult ignored;
        warm_up(scene, options, ignored, false);
    } catch (const SceneError& error) {
        result.error = error.what();
        return result;
    }
    game_clock_use_fixed_step(0.0f);
    gfx::restart_scale();

    std::vector<double> frame, update, draw, swap;
    double scale_sum = 0.0, turned = 0.0;
    const auto start = Clock::now();
    auto last = start;
    while (elapsed_ms(start, last) < (kBenchSettleSeconds + kBenchSeconds) * 1000.0) {
        const double seconds = elapsed_ms(start, last) / 1000.0;
        // Vista indo e voltando 25 graus para cada lado. Cena que ja' gira a camera sozinha escreve por cima.
        const double turn = 25.0 * std::sin(seconds * 1.1);
        g_camera.yaw += (float)(turn - turned);
        turned = turn;
        if (g_world) g_player.hp = 100;     // a luta dura a medida inteira
        const double before = terrain::thread_cpu_ms();
        simulate_step(scene, std::clamp(game_frame_time(), 0.0001f, 0.1f));
        const double simulated = terrain::thread_cpu_ms();
        draw_frame(options);
        const double drawn = terrain::thread_cpu_ms();
        const auto submitted = Clock::now();
        EndDrawing();
        gfx::limit_queue();
        const auto now = Clock::now();
        if (seconds < kBenchSettleSeconds) {
            gfx::take_timings();
            terrain::take_cost();
        } else {
            frame.push_back(elapsed_ms(last, now));
            update.push_back(simulated - before);
            draw.push_back(drawn - simulated);
            swap.push_back(elapsed_ms(submitted, now));
            scale_sum += gfx::scene_scale();
        }
        last = now;
    }
    double total = 0.0;
    for (const double ms : frame) total += ms;
    result.fps = 1000.0 * (double)frame.size() / total;
    result.scale = scale_sum / (double)frame.size();
    result.update_cpu = median(update);
    result.draw_cpu = median(draw);
    result.swap = median(swap);
    std::sort(frame.begin(), frame.end());
    const auto percentile = [&](double p) { return frame[(size_t)(p * (double)(frame.size() - 1) + 0.5)]; };
    result.p50 = percentile(0.50);
    result.p95 = percentile(0.95);
    result.p99 = percentile(0.99);
    result.max = frame.back();
    result.gfx = gfx::take_timings();
    result.ground = terrain::take_cost();
    return result;
}

std::string json_string(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

std::string json_stats(const FrameStats& stats) {
    char text[160];
    std::snprintf(text, sizeof(text),
                  "{\"media\": %.2f, \"min\": %.2f, \"p50\": %.2f, \"p95\": %.2f, \"max\": %.2f}",
                  stats.mean, stats.min, stats.p50, stats.p95, stats.max);
    return text;
}

bool write_report(const std::string& path, const AppOptions& options, const WorldSource& source,
                  const std::vector<SceneResult>& results) {
    std::ofstream file(path);
    file << "{\n"
         << "  \"jogo\": " << json_string(std::string(kGameName) + " " + kGameVersion) << ",\n"
         << "  \"resolucao\": \"" << options.width << "x" << options.height << "\",\n"
         << "  \"escala_da_cena\": " << (options.scale_percent ? options.scale_percent : 100) << ",\n"
         << "  \"gpu\": " << json_string((const char*)glGetString(kGlRenderer)) << ",\n"
         << "  \"opengl\": " << json_string((const char*)glGetString(kGlVersion)) << ",\n";
    if (source.generated) {
        file << "  \"semente\": " << source.generated->seed << ",\n"
             << "  \"geracao_mundo_ms\": " << (long long)source.generation_ms << ",\n";
    } else {
        file << "  \"save\": " << json_string(source.save_path) << ",\n";
    }
    file << "  \"hud\": " << (options.no_hud ? "false" : "true") << ",\n"
         << "  \"cenas\": [\n";
    for (size_t i = 0; i < results.size(); ++i) {
        const SceneResult& result = results[i];
        file << "    {\"nome\": " << json_string(result.name);
        if (result.error.empty()) {
            const SceneResult::Invalid& invalid = result.invalid;
            file << ", \"ok\": " << (result.invalid_pixels() || result.stained_screens() ? "false" : "true")
                 << ", \"pixels_invalidos\": " << result.invalid_pixels();
            if (result.invalid_pixels())
                file << ", \"invalidos\": {\"nan\": " << invalid.nan << ", \"infinito\": " << invalid.infinite
                     << ", \"negativo\": " << invalid.negative << ", \"quadros\": " << invalid.bad_frames
                     << ", \"primeiro\": {\"quadro\": " << invalid.first_frame << ", \"x\": " << invalid.x << ", \"y\": " << invalid.y << "}}";
            file << ", \"quadros_conferidos\": " << invalid.frames << ", \"maior_valor\": " << invalid.brightest;
            if (result.invalid.frames > 1 && !result.measured_frames) file << ", \"maior_quadrado_preto\": " << result.black_square;
            for (const SceneResult::Stained& stained : result.stained)
                file << ", \"estragado_" << stained.name << "\": {\"pixels\": " << stained.pixels << ", \"mudaram_na_tela\": " << stained.changed
                     << ", \"largura\": " << stained.width << ", \"altura\": " << stained.height << ", \"quadrado_preto\": " << stained.black_square << "}";
            file << ", \"aquecimento_passos\": " << result.warmup_steps
                 << ", \"quadros_medidos\": " << result.measured_frames
                 << ", \"cpu_ms\": " << json_stats(result.cpu)
                 << ", \"total_ms\": " << json_stats(result.total);
            if (result.jump.max > 0.0)
                file << ", \"diferenca_entre_quadros\": " << json_stats(result.jump) << ", \"maior_salto\": " << result.worst_jump;
            char gfx_ms[320];
            std::snprintf(gfx_ms, sizeof(gfx_ms),
                          ", \"sombra_cpu_ms\": %.2f, \"sombra_gpu_ms\": %.2f, \"cena_gpu_ms\": %.2f, \"pos_gpu_ms\": %.2f",
                          result.gfx.shadow_cpu, result.gfx.shadow_gpu, result.gfx.scene_gpu, result.gfx.post_gpu);
            file << gfx_ms;
            const terrain::Cost& g = result.ground;
            std::snprintf(gfx_ms, sizeof(gfx_ms),
                          ", \"solo\": {\"cpu\": %.2f, \"sombra_solo\": %.2f, \"sombra_pedras\": %.2f, \"solo\": %.2f, \"pedras\": %.2f, \"agua\": %.2f, \"memoria_mb\": %.0f}",
                          g.cpu, g.shadow_ground, g.shadow_rocks, g.ground, g.rocks, g.water, g.memory);
            file << gfx_ms;
            std::snprintf(gfx_ms, sizeof(gfx_ms), ", \"plantas\": {\"gpu_sem\": %.2f, \"gpu_com\": %.2f, \"cpu_sem\": %.2f, \"cpu_com\": %.2f, \"triangulos\": %d, \"sombra\": %.2f, \"passe\": %.2f, \"cpu\": %.2f}",
                          result.plants.gpu_without, result.plants.gpu_with, result.plants.cpu_without, result.plants.cpu_with, result.plants.triangles, g.shadow_plants, g.plants, g.plants_cpu);
            file << gfx_ms;
        } else {
            file << ", \"ok\": false, \"erro\": " << json_string(result.error);
        }
        file << "}" << (i + 1 < results.size() ? "," : "") << "\n";
    }
    file << "  ]\n}\n";
    return file.good();
}

bool write_bench(const std::string& path, const AppOptions& options, const std::vector<BenchResult>& results) {
    std::ofstream file(path);
    file << "{\n  \"jogo\": " << json_string(std::string(kGameName) + " " + kGameVersion) << ",\n"
         << "  \"resolucao\": \"" << options.width << "x" << options.height << "\",\n"
         << "  \"gpu\": " << json_string((const char*)glGetString(kGlRenderer)) << ",\n  \"cenas\": [\n";
    for (size_t i = 0; i < results.size(); ++i) {
        const BenchResult& r = results[i];
        file << "    {\"nome\": " << json_string(r.name);
        if (!r.error.empty()) {
            file << ", \"erro\": " << json_string(r.error);
        } else {
            char text[640];
            std::snprintf(text, sizeof(text),
                          ", \"fps\": %.1f, \"p50\": %.2f, \"p95\": %.2f, \"p99\": %.2f, \"max\": %.2f, \"escala\": %.3f, "
                          "\"cpu_jogo\": %.2f, \"cpu_desenho\": %.2f, \"troca\": %.2f, \"gpu_sombra\": %.2f, \"gpu_cena\": %.2f, \"gpu_pos\": %.2f, "
                          "\"gpu_solo\": %.2f, \"gpu_pedras\": %.2f, \"gpu_agua\": %.2f, \"gpu_plantas\": %.2f, \"cpu_solo\": %.2f",
                          r.fps, r.p50, r.p95, r.p99, r.max, r.scale, r.update_cpu, r.draw_cpu, r.swap, r.gfx.shadow_gpu, r.gfx.scene_gpu,
                          r.gfx.post_gpu, r.ground.ground, r.ground.rocks, r.ground.water, r.ground.plants, r.ground.cpu);
            file << text;
        }
        file << "}" << (i + 1 < results.size() ? "," : "") << "\n";
    }
    file << "  ]\n}\n";
    return file.good();
}

bool select_scenes(const AppOptions& options, std::vector<VerifyScene>& out) {
    if (options.scenes.empty()) {
        // As varreduras levam minutos cada uma: so' pelo nome.
        for (const VerifyScene& scene : verify_scenes())
            if (!scene.sweep_frames) out.push_back(scene);
        return true;
    }
    for (const std::string& name : options.scenes) {
        const auto& all = verify_scenes();
        auto found = std::find_if(all.begin(), all.end(),
                                  [&](const VerifyScene& scene) { return name == scene.name; });
        if (found == all.end()) {
            std::fprintf(stderr, "cena inexistente: %s (use --list)\n", name.c_str());
            return false;
        }
        out.push_back(*found);
    }
    return true;
}

// Uma pasta de dados so' desta verificacao. Os JSON que sobraram de uma execucao anterior saem antes,
// senao a mesma cena dependeria do que foi salvo nela.
bool use_isolated_data_dir(const std::string& out_dir) {
    const std::string data_dir = out_dir + "_dados_verificacao";
    if (!set_user_data_dir(data_dir)) return false;
    std::error_code ignored;
    for (const auto& entry : std::filesystem::directory_iterator(data_dir, ignored)) {
        if (entry.path().extension() == ".json") std::filesystem::remove(entry.path(), ignored);
    }
    return true;
}

bool open_hidden_window(const AppOptions& options) {
    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_WINDOW_HIDDEN | FLAG_WINDOW_UNDECORATED | FLAG_WINDOW_UNFOCUSED);
    InitWindow(options.width, options.height, kGameName);
    if (!IsWindowReady()) {
        std::fprintf(stderr, "nao foi possivel abrir a janela com OpenGL 3.3\n");
        return false;
    }
    if (GetRenderWidth() != options.width || GetRenderHeight() != options.height) {
        std::fprintf(stderr, "o Windows limitou a janela a %dx%d (pedido: %dx%d)\n", GetRenderWidth(),
                     GetRenderHeight(), options.width, options.height);
        return false;
    }
    return true;
}

}  // namespace

void list_verify_scenes() {
    for (const VerifyScene& scene : verify_scenes()) std::printf("%-26s %s\n", scene.name, scene.shows);
}

int run_verify_mode(const AppOptions& requested) {
    std::vector<VerifyScene> scenes;
    if (!select_scenes(requested, scenes)) return 2;

    AppOptions options = requested;
    std::error_code error;
    std::filesystem::create_directories(options.out_dir, error);
    options.out_dir = std::filesystem::absolute(options.out_dir, error).string() + "\\";
    if (error || (!user_data_dir_is_custom() && !use_isolated_data_dir(options.out_dir))) {
        std::fprintf(stderr, "nao foi possivel usar a pasta %s\n", options.out_dir.c_str());
        return 1;
    }

    if (!open_hidden_window(options)) return 1;
    if (options.bench) ClearWindowState(FLAG_VSYNC_HINT);
    block_saving();
    g_hide_hud = options.no_hud;
    g_capture_scale = (float)options.scale_percent / 100.0f;
    load_game_systems(false);
    session_state_capture();

    WorldSource source;
    source.save_path = options.load_path;
    if (source.save_path.empty()) {
        const auto start = Clock::now();
        source.generated = std::make_unique<World>(kWorldWidth, kWorldHeight,
                                                   options.has_seed ? options.seed : kDefaultSeed);
        source.generation_ms = elapsed_ms(start, Clock::now());
        std::printf("mundo %u gerado em %.1f s\n", source.generated->seed, source.generation_ms / 1000.0);
    }

    if (options.bench) {
        std::vector<BenchResult> measured;
        bool ok = true;
        for (const VerifyScene& scene : scenes) {
            measured.push_back(bench_scene(scene, source, options));
            const BenchResult& r = measured.back();
            ok = ok && r.error.empty();
            if (r.error.empty())
                std::printf("%-22s %5.1f quadros/s  p50 %.1f  p95 %.1f  p99 %.1f  cena %.0f%%  cpu %.1f+%.1f  placa %.1f\n", scene.name, r.fps, r.p50,
                            r.p95, r.p99, 100.0 * r.scale, r.update_cpu, r.draw_cpu, r.gfx.shadow_gpu + r.gfx.scene_gpu + r.gfx.post_gpu);
            else
                std::fprintf(stderr, "%-22s FALHOU: %s\n", scene.name, r.error.c_str());
            std::fflush(stdout);
        }
        ok = write_bench(options.out_dir + "bench.json", options, measured) && ok;
        unload_game_systems();
        return ok ? 0 : 1;
    }

    std::vector<SceneResult> results;
    int failures = 0;
    for (const VerifyScene& scene : scenes) {
        const SceneResult result = run_scene(scene, source, options);
        if (result.invalid_pixels()) {
            ++failures;
            const SceneResult::Invalid& invalid = result.invalid;
            std::fprintf(stderr, "%-26s FALHOU: %d pixels invalidos em %d de %d quadros; o primeiro em (%d, %d) do quadro %d\n", scene.name,
                         result.invalid_pixels(), invalid.bad_frames, invalid.frames, invalid.x, invalid.y, invalid.first_frame);
        } else if (result.stained_screens()) {
            ++failures;
            std::fprintf(stderr, "%-26s FALHOU: a tela suja em %d de %d casos de pixel estragado\n", scene.name, result.stained_screens(),
                         (int)result.stained.size());
        } else if (result.error.empty() && scene.stain) {
            std::printf("%-26s a tela sai limpa nos %d casos de pixel estragado\n", scene.name, (int)result.stained.size());
        } else if (result.error.empty() && scene.sweep_frames) {
            std::printf("%-26s %d quadros conferidos, nenhum pixel invalido\n", scene.name, result.invalid.frames);
        } else if (result.error.empty()) {
            std::printf("%-26s %6.1f ms por quadro (p95 %.1f)\n", scene.name, result.total.mean, result.total.p95);
        } else {
            ++failures;
            std::fprintf(stderr, "%-26s FALHOU: %s\n", scene.name, result.error.c_str());
        }
        std::fflush(stdout);
        results.push_back(result);
    }

    if (!write_report(options.out_dir + "report.json", options, source, results)) {
        std::fprintf(stderr, "nao foi possivel gravar o report.json\n");
        ++failures;
    }
    unload_game_systems();
    return failures == 0 ? 0 : 1;
}
