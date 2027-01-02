#pragma once

#include "raylib_platform.h"

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

// Motor de desenho: sombra, cena em HDR com luz por pixel e pós-processamento. Um quadro é:
//
//     gfx::begin_frame(...);
//     for (int c = 0; c < gfx::kCascades; ++c)
//         if (gfx::begin_shadow(c)) { ...cada <nome>_draw(gfx::Pass::Shadow)... }
//     gfx::begin_scene();
//     gfx::begin_pass(gfx::Pass::Opaque);        ...
//     gfx::draw_sky();                           // só onde nada opaco tapou
//     gfx::begin_pass(gfx::Pass::Transparent);   ...
//     gfx::end_frame();                          // pós; daqui em diante é interface, na janela
//
// Se os shaders não compilarem, begin_frame registra no log e as mesmas chamadas desenham direto na
// janela com o shader padrão da raylib: feio, mas nunca tela preta.
namespace gfx {

constexpr int kCascades = 2;
constexpr int kMaxLights = 16;

enum class Pass { Shadow, Opaque, Transparent };

struct PointLight {
    Vector3 position;
    float radius;
    Vector3 color;      // linear, na mesma escala do sol
};

// O céu do quadro. Cores lineares, na escala da cena; direções no mundo; tamanhos em radianos. A névoa usa
// a mesma cor de ar (sky.glsl), então o que some na distância some na cor do céu atrás.
struct Sky {
    Vector3 sun_dir{0.0f, 1.0f, 0.0f};      // o sol de verdade, mesmo abaixo do horizonte
    Vector3 sun_disc{};
    float sun_radius = 0.01f;

    Vector3 zenith{}, horizon{}, glow{}, halo{};
    float haze = 3.0f;                      // quanto a cor do horizonte sobe
    float halo_width = 40.0f;               // maior = halo mais estreito
    Vector3 haze_tint{1.0f, 1.0f, 1.0f};    // tom da névoa a meia distância

    float veil = 0.0f;                      // véu alto de poeira, 0..1
    float clouds = 0.0f;                    // parte do céu com cúmulos
    float overcast = 0.0f;                  // 1 = céu fechado: nenhum astro aparece
    Vector2 cloud_drift{};                  // metros

    float stars = 0.0f, star_share = 0.0f, milky_way = 0.0f;
    Vector2 star_turn{1.0f, 0.0f};          // cosseno e seno do giro do céu
    Vector3 meteor_head{}, meteor_tail{};   // estrela cadente
    float meteor_light = 0.0f;

    Vector3 moon_dir[2]{};
    float moon_radius[2]{};
    Vector3 planet_dir{}, planet_axis{0.0f, 1.0f, 0.0f};
    float planet_radius = 0.0f;
};

// Parede de poeira: um plano que anda no rumo do vento; o que está para trás dele e abaixo do topo é poeira.
struct Storm {
    Vector3 color{};
    float density = 0.0f;                   // por metro; 0 = não há
    Vector2 heading{1.0f, 0.0f};
    float gap = 0.0f;                       // metros do olho até o plano; negativo = o olho está dentro
    float top = 0.0f;                       // altura a partir de fog_height
};

// Segundos em que toda animação dos shaders fecha ciclos inteiros: a volta do relógio não aparece. Quem usar
// uTime num shader precisa de velocidade múltipla de 1/kTimeLoop (ou de 2*pi/kTimeLoop, em seno).
constexpr float kTimeLoop = 5000.0f;

// O que o jogo decide a cada quadro. Cores lineares, antes da exposição; direções no mundo.
struct Environment {
    Vector3 sun_dir{0.0f, 1.0f, 0.0f};      // aponta PARA o sol; de noite, para a lua
    Vector3 sun_color{};                    // zero onde o céu não chega
    Vector3 sky_ambient{}, ground_ambient{};
    Sky sky;
    float fog_density = 0.0f;               // por metro, na altura fog_height
    float fog_height = 0.0f;
    float fog_falloff = 0.0f;
    Storm storm;
    float wet = 0.0f;                       // chão molhado, 0..1
    float horizon = 1000.0f;                // onde o relevo carregado acaba
    float exposure = 1.0f;
    float time = 0.0f;                      // relógio das animações, dando a volta em kTimeLoop
    std::vector<PointLight> lights;         // só as kMaxLights primeiras contam
};

struct View {
    int width = 0, height = 0;              // da janela
    Vector3 eye{};
    Vector3 focus{};                        // em volta de quem a sombra tem mais detalhe
    float near_plane = 0.1f, far_plane = 1000.0f;
};

struct Options {
    bool enabled = true;                    // falso força o caminho simples
    bool shadows = true;
    float max_scale = 1.0f;                 // resolução interna sobre a da janela, no máximo
    float gpu_budget_ms = 14.0f;            // acima disto por quadro a resolução interna desce
    float fixed_scale = 0.0f;               // > 0 = esta, sem medir nada
    int cascades = kCascades;               // 1 = só a cascata próxima faz sombra
    float brightness = 1.0f;                // multiplica a exposição final, no pós
    float bloom = 0.0f, vignette = 0.0f;
};

// Projeção e câmera são as matrizes atuais do rlgl.
void begin_frame(const View& view, const Environment& environment, const Options& options);
bool begin_shadow(int cascade);             // falso: esta cascata não é desenhada neste quadro
void begin_scene();
void begin_pass(Pass pass);
void draw_sky();

// Gotas ou grãos caindo em volta do olho, no Pass::Transparent. A placa calcula cada um pelo relógio do
// quadro: não há estado nem vértice a enviar.
struct Drops {
    int count = 0;
    Vector3 box{};                          // região em volta do olho, em metros
    Vector3 velocity{};
    Vector3 travel{};                       // quanto já andou, dando a volta em 20 caixas
    float width = 0.0f, length = 0.0f;
    Vector3 color{};                        // linear
    float alpha = 0.0f;
};
void draw_drops(const Drops& drops);
void end_frame();
float scene_scale();                        // resolução da cena sobre a da janela, neste quadro
void restart_scale();                       // esquece a resolução escolhida até aqui: recomeça do máximo
// Depois de cada troca de quadro com a janela oculta: nela a troca não espera ninguém, e a fila da placa cresceria sem
// fim. Segura o processador dois quadros à frente da placa, como o driver faz com a janela à vista.
void limit_queue();
void shutdown();

// Esfera que aparece no passe atual (câmera ou cascata de sombra).
bool visible(Vector3 center, float radius);
// Os planos de visible(), virados para dentro: para guardar uma escolha enquanto a câmera quase não muda.
const std::array<Vector4, 6>& view_planes();

// Para onde está o sol do quadro, ou a lua: unitário, do chão para ela.
Vector3 light_direction();

// Sombra do que fica parado: refazer os vértices a cada quadro e cascata custava mais que o resto do
// passe. `emit` desenha no rlgl só quando `key` muda; no mais, a malha gravada volta direto da placa.
// Uso só no Pass::Shadow. Dentro de emit, visible() responde sempre sim.
class ShadowCache {
public:
    void draw(uint64_t key, const std::function<void()>& emit);

private:
    void record(const std::function<void()>& emit);
    unsigned m_vertex_array = 0, m_buffer = 0;
    int m_vertices = 0;
    bool m_recorded = false;
    uint64_t m_key = 0;
    Vector3 m_center{};
    float m_radius = 0.0f;
};

// Brilhos somados à cena (halo, feixe, chama), no lote do rlgl. A cor é a que deve aparecer na tela.
void begin_glow();
void end_glow();

// Para DrawMesh: o material do passe atual. Chamar a cada desenho, logo antes dele.
Shader mesh_shader();

// Malha com índices, já em espaço de mundo, no Pass::Shadow. DrawMesh sobe por peça uma dúzia de uniformes
// que a sombra não lê, e são centenas de pedaços de relevo.
void draw_shadow(const Mesh& mesh);

// Shader de assets/shaders com #include resolvido, bloco Frame e mapa de sombra ligados. id 0 = não
// compilou (o motivo vai para o log).
Shader load_shader(const char* vertex, const char* fragment);

// Peça que brilha por conta própria: vai somada em u, para não descarregar o lote a cada lâmpada.
// Nível 1 aparece na tela com a cor dada; cada nível acima é 2,8 vezes mais forte.
float emissive_u(float level);

// Enquanto existir, as peças sem textura do lote brilham.
struct Emissive {
    explicit Emissive(float level = 1.0f) { rlTexCoord2f(emissive_u(level), 0.0f); }
    ~Emissive() { rlTexCoord2f(0.0f, 0.0f); }
    Emissive(const Emissive&) = delete;
    Emissive& operator=(const Emissive&) = delete;
};

// Cor de tela (sRGB) -> linear, e a cor linear que, exposta e corrigida, volta a ser ela na tela.
Vector3 to_linear(Vector3 srgb);
Vector3 from_display(Vector3 srgb);

// Custo por quadro desde a última leitura, em ms, sem contar os quadros que destoam.
struct Timings { double shadow_cpu, shadow_gpu, scene_gpu, post_gpu; };
Timings take_timings();

}  // namespace gfx
