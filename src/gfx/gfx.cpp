#include "gfx/gfx.h"

#include "game_clock.h"
#include "gfx/gl.h"
#include "gfx/internal.h"
#include "gfx/scale.h"
#include "raymath.h"
#include "terrain/cpu_clock.h"
#include "user_paths.h"

#include <algorithm>
#include <chrono>

namespace gfx {
namespace {

using Clock = std::chrono::steady_clock;

// Espelho do bloco std140 de assets/shaders/frame.glsl. Mudou aqui, muda lá.
struct FrameBlock {
    float16 view_proj, inv_view_proj, shadow_matrix[kCascades];
    Vector3 camera_pos;     float time;
    Vector3 sun_dir;        float exposure;
    Vector3 sun_color;      float shadows;
    Vector3 sky_ambient;    float fog_density;
    Vector3 ground_ambient; float fog_height;
    Vector3 haze_tint;      float fog_falloff;
    Vector4 lens;
    Vector2 resolution, shadow_texel;
    float horizon;
    int light_count;
    float wet, unused;
    Vector3 sky_sun;        float sky_haze;
    Vector3 sky_zenith;     float sky_halo_width;
    Vector3 sky_horizon;    float sky_clouds;
    Vector3 sky_glow;       float sky_unused0;
    Vector3 sky_halo;       float sky_unused1;
    Vector2 cloud_drift, sky_unused2;
    Vector3 storm_color;    float storm_density;
    Vector2 storm_dir;      float storm_gap, storm_top;
    Vector4 light_pos[kMaxLights], light_color[kMaxLights];
};
static_assert(sizeof(FrameBlock) == 4*64 + 6*16 + 3*16 + 8*16 + 2*16*kMaxLights, "FrameBlock fora do formato std140");

constexpr int kShadowSize = 2048;
// Raio coberto por cascata, em metros: a primeira dá 1,8 cm por texel aos pés do jogador.
constexpr float kCascadeRadius[kCascades] = {18.0f, 110.0f};
constexpr float kShadowReach = 400.0f;      // até onde, na direção da luz, algo ainda projeta sombra

// Média da metade do meio: outro programa na mesma placa estoura alguns quadros, e o que é refeito quadro sim, quadro não
// dá dois valores que a mediana não representa.
class Samples {
public:
    void add(double ms) { m_ms[m_count++ % kSize] = ms; }
    double take_middle() {
        const int count = std::min(m_count, kSize), first = count/4, last = count - count/4;
        m_count = 0;
        if (!count) return 0.0;
        std::sort(m_ms, m_ms + count);
        double sum = 0.0;
        for (int i = first; i < last; ++i) sum += m_ms[i];
        return sum/(double)(last - first);
    }

private:
    static constexpr int kSize = 128;
    double m_ms[kSize] = {};
    int m_count = 0;
};

// Tempo de GPU sem travar: a resposta é lida alguns quadros depois.
class GpuTimer {
public:
    void begin() {
        collect();
        m_running = m_head - m_tail < kSlots;
        if (!m_running) return;
        if (!m_queries[0]) glGenQueries(kSlots, m_queries);
        glBeginQuery(GL_TIME_ELAPSED, m_queries[m_head % kSlots]);
    }
    void end() {
        if (!m_running) return;
        glEndQuery(GL_TIME_ELAPSED);
        glFlush();      // sem isto o fim só chega à placa no envio seguinte, e a espera entra na conta
        ++m_head;
        m_running = false;
    }
    double take_middle() {
        collect();
        return m_samples.take_middle();
    }
    double last() const { return m_last; }
    int frames() const { return m_tail; }       // quantos já foram medidos
    void shutdown() {
        if (m_queries[0]) glDeleteQueries(kSlots, m_queries);
        *this = {};
    }

private:
    static constexpr int kSlots = 4;
    void collect() {
        for (; m_tail < m_head; ++m_tail) {
            int ready = 0;
            glGetQueryObjectiv(m_queries[m_tail % kSlots], GL_QUERY_RESULT_AVAILABLE, &ready);
            if (!ready) return;
            GLuint64 ns = 0;
            glGetQueryObjectui64v(m_queries[m_tail % kSlots], GL_QUERY_RESULT, &ns);
            m_last = (double)ns / 1e6;
            m_samples.add(m_last);
        }
    }
    unsigned m_queries[kSlots] = {};
    int m_head = 0, m_tail = 0;
    double m_last = 0.0;
    Samples m_samples;
    bool m_running = false;
};

// Recursos da placa: criados no primeiro quadro, valem até shutdown().
bool s_attempted = false, s_loaded = false;
Shader s_lit{}, s_glow{}, s_mesh{}, s_shadow{};
unsigned s_frame_buffer = 0, s_shadow_map = 0, s_shadow_fbo[kCascades] = {};

// O quadro em andamento.
bool s_active = false, s_shadows = false;
Pass s_pass = Pass::Opaque;
View s_view;
Options s_options;
Sky s_sky;
Matrix s_camera_view, s_camera_projection, s_light_view, s_light_projection[kCascades];
std::array<Vector4, 6> s_planes{};
Vector3 s_light_direction{0.0f, 1.0f, 0.0f};

// O que passa de um quadro ao seguinte e depende de onde se olha: com a tela dividida, um por vista, cada um com o
// seu mapa de sombra e os seus alvos.
struct ViewState {
    DynamicScale dynamic;
    GpuShare share;
    double last_cpu_ms = 0.0;               // processador gasto pela thread até o quadro anterior
    int scaled_frames = 0;
    float scale = 1.0f;
    // Como cada cascata foi desenhada da última vez, para o mapa dela valer por mais um quadro.
    struct Cascade { Matrix to_map{}; Vector3 center{}; bool ready = false, due = true; } cascades[kCascades];
    bool odd_frame = false;
};
ViewState s_state;

GpuTimer s_shadow_timer, s_scene_timer, s_post_timer;
Clock::time_point s_shadow_start;
Samples s_shadow_cpu;

// O lote da raylib tem um buffer só: cada envio escreve por cima do que a placa ainda está lendo, e o driver
// espera ela acabar. Com vários em rodízio ninguém espera. São muitos porque a raylib passa ao próximo até
// em descarga vazia, umas 27 por quadro: o rodízio tem de cobrir os quadros que a placa ainda não terminou.
constexpr int kBatchBuffers = 160, kBatchQuads = 1024;
rlRenderBatch s_batch{};

// Lote só para gravar sombras: descarregar um lote apaga o que ele tinha, então cada gravação tem de
// caber inteira.
constexpr int kRecordQuads = 65536;
rlRenderBatch s_record{};
bool s_recording = false;

void create_shadow_map() {
    glGenTextures(1, &s_shadow_map);
    glBindTexture(GL_TEXTURE_2D_ARRAY, s_shadow_map);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT24, kShadowSize, kShadowSize, kCascades, 0,
                 GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    glGenFramebuffers(kCascades, s_shadow_fbo);
    for (int c = 0; c < kCascades; ++c) {
        glBindFramebuffer(GL_FRAMEBUFFER, s_shadow_fbo[c]);
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, s_shadow_map, 0, c);
        glDrawBuffer(GL_NONE);
        glReadBuffer(GL_NONE);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

bool load() {
    s_lit = load_shader("batch.vs", "lit.fs");
    s_glow = load_shader("batch.vs", "glow.fs");
    s_mesh = load_shader("mesh.vs", "lit.fs");
    s_shadow = load_shader("shadow.vs", "shadow.fs");
    const bool post_ok = post::load();
    if (!post_ok || !s_lit.id || !s_glow.id || !s_mesh.id || !s_shadow.id) {
        log_line("motor de desenho desligado: o jogo segue no caminho simples");
        return false;
    }
    glGenBuffers(1, &s_frame_buffer);
    glBindBuffer(GL_UNIFORM_BUFFER, s_frame_buffer);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(FrameBlock), nullptr, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    create_shadow_map();
    sky::load();
    // O shader padrão não tem normal e a raylib liga esse canal só no lote dela; a interface desenha as
    // formas redondas por ele.
    int* locations = rlGetShaderLocsDefault();
    locations[SHADER_LOC_VERTEX_NORMAL] = RL_DEFAULT_SHADER_ATTRIB_LOCATION_NORMAL;
    s_batch = rlLoadRenderBatch(kBatchBuffers, kBatchQuads);
    locations[SHADER_LOC_VERTEX_NORMAL] = -1;
    rlSetRenderBatchActive(&s_batch);
    return true;
}

// O pós é o último do quadro: quando a medida dele chega, as outras duas já chegaram.
float choose_scale(const Options& options) {
    if (options.fixed_scale > 0.0f) return options.fixed_scale;
    const double cost = (s_shadows ? s_shadow_timer.last() : 0.0) + s_scene_timer.last() + s_post_timer.last();
    const double cpu = terrain::thread_cpu_ms();
    s_state.share.add((float)cost, (float)(cpu - s_state.last_cpu_ms), 1000.0f*game_frame_time(), options.gpu_budget_ms);
    s_state.last_cpu_ms = cpu;
    if (s_post_timer.frames() != s_state.scaled_frames) {
        s_state.scaled_frames = s_post_timer.frames();
        s_state.dynamic.add((float)cost, s_state.share.budget(options.gpu_budget_ms), options.max_scale);
    }
    return s_state.dynamic.scale(options.max_scale);
}

// Planos de recorte de uma matriz mundo -> tela (Gribb e Hartmann), com a normal para dentro.
void set_planes(const Matrix& m) {
    const Vector4 x{m.m0, m.m4, m.m8, m.m12}, y{m.m1, m.m5, m.m9, m.m13};
    const Vector4 z{m.m2, m.m6, m.m10, m.m14}, w{m.m3, m.m7, m.m11, m.m15};
    const Vector4 rows[3] = {x, y, z};
    for (int i = 0; i < 6; ++i) {
        const float sign = (i & 1) ? -1.0f : 1.0f;
        const Vector4& r = rows[i / 2];
        const Vector4 p{w.x + sign*r.x, w.y + sign*r.y, w.z + sign*r.z, w.w + sign*r.w};
        const float length = std::sqrt(p.x*p.x + p.y*p.y + p.z*p.z);
        s_planes[i] = {p.x/length, p.y/length, p.z/length, p.w/length};
    }
}

// A caixa da cascata anda de texel em texel: a sombra não ferve quando o jogador anda ou gira.
Matrix place_cascade(int cascade, Vector3 center) {
    const float radius = kCascadeRadius[cascade], texel = 2.0f*radius/(float)kShadowSize;
    const Vector3 at = Vector3Transform(center, s_light_view);
    const float x = std::floor(at.x/texel)*texel, y = std::floor(at.y/texel)*texel;
    s_light_projection[cascade] = MatrixOrtho(x - radius, x + radius, y - radius, y + radius,
                                              -at.z - kShadowReach, -at.z + kShadowReach);
    const Matrix to_unit = MatrixMultiply(MatrixScale(0.5f, 0.5f, 0.5f), MatrixTranslate(0.5f, 0.5f, 0.5f));
    return MatrixMultiply(MatrixMultiply(s_light_view, s_light_projection[cascade]), to_unit);
}

// A cascata larga é refeita quadro sim, quadro não: a 18 m ou mais, uma sombra um quadro atrasada não se percebe.
void place_cascades(Vector3 focus) {
    constexpr float kDrift = 8.0f;      // metros: salto da câmera não espera a vez
    // Adiantada na direção do olhar: metade da caixa atrás da câmera seria mapa jogado fora.
    const Vector3 ahead = Vector3Normalize({-s_camera_view.m2, 0.0f, -s_camera_view.m10});
    s_state.odd_frame = !s_state.odd_frame;
    for (int c = 0; c < kCascades; ++c) {
        ViewState::Cascade& cascade = s_state.cascades[c];
        const Vector3 center = Vector3Add(focus, Vector3Scale(ahead, 0.45f*kCascadeRadius[c]));
        cascade.due = c == 0 || !cascade.ready || s_state.odd_frame || Vector3Distance(center, cascade.center) > kDrift;
        if (!cascade.due) continue;
        cascade.to_map = place_cascade(c, center);
        cascade.center = center;
        cascade.ready = c < s_options.cascades;
    }
}

void use_batch_shader(const Shader& shader) {
    if (s_active) rlSetShader(shader.id, shader.locs);
    else rlSetShader(rlGetShaderIdDefault(), rlGetShaderLocsDefault());
}

void reset_batch_state() {
    rlSetTexture(rlGetTextureIdDefault());
    rlTexCoord2f(0.0f, 0.0f);
    rlNormal3f(0.0f, 0.0f, 0.0f);       // sem normal: o shader usa a do plano do triângulo
}

void finish_shadows() {
    if (!s_shadows) return;
    rlDrawRenderBatchActive();
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDisable(GL_DEPTH_CLAMP);
    s_shadow_timer.end();
    s_shadow_cpu.add(std::chrono::duration<double, std::milli>(Clock::now() - s_shadow_start).count());
    rlSetMatrixModelview(s_camera_view);
    rlSetMatrixProjection(s_camera_projection);
}

}  // namespace

void begin_frame(const View& view, const Environment& environment, const Options& options) {
    rlDrawRenderBatchActive();
    if (!s_attempted) {
        s_attempted = true;
        s_loaded = load();
    }
    s_view = view;
    s_options = options;
    s_sky = environment.sky;
    s_camera_view = rlGetMatrixModelview();
    s_camera_projection = rlGetMatrixProjection();
    const Matrix view_proj = MatrixMultiply(s_camera_view, s_camera_projection);
    set_planes(view_proj);

    s_state.scale = choose_scale(options);
    const int width = std::max(1, (int)std::lround((float)view.width*s_state.scale));
    const int height = std::max(1, (int)std::lround((float)view.height*s_state.scale));
    s_active = s_loaded && options.enabled && view.width > 0 && view.height > 0 && post::resize(width, height);
    s_shadows = false;
    if (!s_active) return;

    const Vector3 sun = Vector3Normalize(environment.sun_dir), light = environment.sun_color;
    s_shadows = options.shadows && light.x + light.y + light.z > 0.0f;

    FrameBlock block{};
    block.view_proj = MatrixToFloatV(view_proj);
    block.inv_view_proj = MatrixToFloatV(MatrixInvert(view_proj));
    if (s_shadows) {
        s_light_view = MatrixLookAt({0.0f, 0.0f, 0.0f}, Vector3Negate(sun), {0.0f, 1.0f, 0.0f});
        place_cascades(view.focus);
        for (int c = 0; c < kCascades; ++c) block.shadow_matrix[c] = MatrixToFloatV(s_state.cascades[c].to_map);
    } else {
        for (ViewState::Cascade& cascade : s_state.cascades) cascade.ready = false;
    }
    block.camera_pos = view.eye;
    block.time = environment.time;
    block.sun_dir = s_light_direction = sun;
    block.exposure = environment.exposure;
    block.sun_color = light;
    block.shadows = s_shadows ? 1.0f : 0.0f;
    block.sky_ambient = environment.sky_ambient;
    block.fog_density = environment.fog_density;
    block.ground_ambient = environment.ground_ambient;
    block.fog_height = environment.fog_height;
    block.haze_tint = s_sky.haze_tint;
    block.fog_falloff = environment.fog_falloff;
    block.lens = {1.0f/s_camera_projection.m0, 1.0f/s_camera_projection.m5, view.near_plane, view.far_plane};
    block.resolution = {(float)width, (float)height};
    block.shadow_texel = {2.0f*kCascadeRadius[0]/kShadowSize, 2.0f*kCascadeRadius[1]/kShadowSize};
    block.horizon = environment.horizon;
    block.light_count = (int)std::min(environment.lights.size(), (size_t)kMaxLights);
    block.sky_sun = Vector3Normalize(s_sky.sun_dir);
    block.sky_haze = s_sky.haze;
    block.sky_zenith = s_sky.zenith;
    block.sky_halo_width = s_sky.halo_width;
    block.sky_horizon = s_sky.horizon;
    block.sky_clouds = s_sky.clouds;
    block.sky_glow = s_sky.glow;
    block.sky_halo = s_sky.halo;
    block.cloud_drift = s_sky.cloud_drift;
    block.wet = environment.wet;
    block.storm_color = environment.storm.color;
    block.storm_density = environment.storm.density;
    block.storm_dir = environment.storm.heading;
    block.storm_gap = environment.storm.gap;
    block.storm_top = environment.storm.top;
    for (int i = 0; i < block.light_count; ++i) {
        const PointLight& l = environment.lights[i];
        block.light_pos[i] = {l.position.x, l.position.y, l.position.z, 1.0f/(l.radius*l.radius)};
        block.light_color[i] = {l.color.x, l.color.y, l.color.z, 0.0f};
    }
    glBindBuffer(GL_UNIFORM_BUFFER, s_frame_buffer);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(block), &block);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    glBindBufferBase(GL_UNIFORM_BUFFER, kFrameBinding, s_frame_buffer);
    glActiveTexture(GL_TEXTURE0 + kShadowUnit);
    glBindTexture(GL_TEXTURE_2D_ARRAY, s_shadow_map);
    glActiveTexture(GL_TEXTURE0);
    sky::bind_map();
}

bool begin_shadow(int cascade) {
    if (!s_shadows) return false;
    if (cascade >= s_options.cascades) {
        // Limpa em vez de pular: o mapa antigo continuaria fazendo sombra. Profundidade 1 = iluminado.
        rlDrawRenderBatchActive();
        glBindFramebuffer(GL_FRAMEBUFFER, s_shadow_fbo[cascade]);
        glDepthMask(GL_TRUE);
        glClear(GL_DEPTH_BUFFER_BIT);
        return false;
    }
    if (!s_state.cascades[cascade].due) return false;
    if (cascade == 0) {
        s_shadow_start = Clock::now();
        s_shadow_timer.begin();
    } else {
        rlDrawRenderBatchActive();
    }
    s_pass = Pass::Shadow;
    glBindFramebuffer(GL_FRAMEBUFFER, s_shadow_fbo[cascade]);
    glViewport(0, 0, kShadowSize, kShadowSize);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glClear(GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_CLAMP);           // quem está além do alcance fica achatado no limite, não some
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(1.5f, 2.0f);
    rlDisableBackfaceCulling();         // as peças do jogo não têm orientação de face consistente
    use_batch_shader(s_shadow);
    rlSetMatrixModelview(s_light_view);
    rlSetMatrixProjection(s_light_projection[cascade]);
    set_planes(MatrixMultiply(s_light_view, s_light_projection[cascade]));
    reset_batch_state();
    return true;
}

void begin_scene() {
    finish_shadows();
    set_planes(MatrixMultiply(s_camera_view, s_camera_projection));
    if (s_active) {
        s_scene_timer.begin();
        glBindFramebuffer(GL_FRAMEBUFFER, post::scene_target());
        glViewport(0, 0, (int)std::lround((float)s_view.width*s_state.scale), (int)std::lround((float)s_view.height*s_state.scale));
    } else {
        glViewport(0, 0, s_view.width, s_view.height);
    }
    glDepthMask(GL_TRUE);
    // O horizonte liso atrás de tudo: no caminho simples, já como cor de tela.
    auto shown = [](float v) { return s_active ? v : std::pow(v/(0.6f + v), 1.0f/2.2f); };
    glClearColor(shown(s_sky.horizon.x), shown(s_sky.horizon.y), shown(s_sky.horizon.z), 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    rlDisableBackfaceCulling();
    reset_batch_state();
}

void draw_sky() {
    rlDrawRenderBatchActive();
    if (s_active) sky::draw(s_sky, s_camera_view, {1.0f/s_camera_projection.m0, 1.0f/s_camera_projection.m5, 0.0f, 0.0f});
}

void begin_pass(Pass pass) {
    rlDrawRenderBatchActive();
    s_pass = pass;
    rlEnableDepthTest();
    if (pass == Pass::Transparent) rlDisableDepthMask();
    else rlEnableDepthMask();
    rlSetBlendMode(RL_BLEND_ALPHA);
    use_batch_shader(s_lit);
    reset_batch_state();
}

void draw_drops(const Drops& drops) {
    rlDrawRenderBatchActive();
    if (s_active && drops.count > 0 && drops.alpha > 0.0f) sky::draw_drops(drops, MatrixMultiply(s_camera_view, s_camera_projection));
}

void end_frame() {
    rlDrawRenderBatchActive();
    rlEnableDepthMask();
    if (s_active) {
        s_scene_timer.end();
        s_post_timer.begin();
        post::run(s_view.width, s_view.height, s_options.bloom, s_options.vignette, s_options.brightness);
        s_post_timer.end();
    }
    s_active = false;
    use_batch_shader(s_lit);        // com s_active falso: volta o shader padrão da raylib, para a interface
    reset_batch_state();
}

float scene_scale() { return s_state.scale; }

void restart_scale() {
    s_state.dynamic = {};
    s_state.share = {};
}

void limit_queue() {
    constexpr int kAhead = 2;
    static GLsync fences[kAhead] = {};
    static int next = 0;
    GLsync& oldest = fences[next];
    next = (next + 1)%kAhead;
    if (oldest) {
        glClientWaitSync(oldest, GL_SYNC_FLUSH_COMMANDS_BIT, 2'000'000'000);
        glDeleteSync(oldest);
    }
    oldest = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

void shutdown() {
    post::unload();
    sky::unload();
    for (Shader* shader : {&s_lit, &s_glow, &s_mesh, &s_shadow}) {
        if (shader->id) UnloadShader(*shader);
        *shader = {};
    }
    if (s_frame_buffer) glDeleteBuffers(1, &s_frame_buffer);
    if (s_shadow_map) {
        glDeleteFramebuffers(kCascades, s_shadow_fbo);
        glDeleteTextures(1, &s_shadow_map);
    }
    for (GpuTimer* timer : {&s_shadow_timer, &s_scene_timer, &s_post_timer}) timer->shutdown();
    if (s_record.vertexBuffer) rlUnloadRenderBatch(s_record);
    if (s_batch.vertexBuffer) {
        rlSetRenderBatchActive(nullptr);
        rlUnloadRenderBatch(s_batch);
    }
    s_record = s_batch = {};
    s_frame_buffer = s_shadow_map = 0;
    s_attempted = s_loaded = s_active = false;
    s_state = {};
}

bool visible(Vector3 center, float radius) {
    if (s_recording) return true;
    for (const Vector4& p : s_planes)
        if (p.x*center.x + p.y*center.y + p.z*center.z + p.w < -radius) return false;
    return true;
}

const std::array<Vector4, 6>& view_planes() { return s_planes; }

Vector3 light_direction() { return s_light_direction; }

static void bind_shadow_shader() {
    glUseProgram(s_shadow.id);
    glUniformMatrix4fv(s_shadow.locs[SHADER_LOC_MATRIX_MVP], 1, GL_FALSE,
                       MatrixToFloatV(MatrixMultiply(rlGetMatrixModelview(), rlGetMatrixProjection())).v);
}

void draw_shadow(const Mesh& mesh) {
    bind_shadow_shader();
    glBindVertexArray(mesh.vaoId);
    glDrawElements(GL_TRIANGLES, mesh.triangleCount*3, GL_UNSIGNED_SHORT, nullptr);
    glBindVertexArray(0);
}

void ShadowCache::record(const std::function<void()>& emit) {
    if (!s_record.vertexBuffer) s_record = rlLoadRenderBatch(1, kRecordQuads);
    rlSetRenderBatchActive(&s_record);
    s_recording = true;
    emit();
    s_recording = false;

    static std::vector<Vector3> triangles;
    triangles.clear();
    const Vector3* vertex = (const Vector3*)s_record.vertexBuffer[0].vertices;
    for (int i = 0; i < s_record.drawCounter; ++i) {
        const rlDrawCall& call = s_record.draws[i];
        if (call.mode == RL_TRIANGLES) triangles.insert(triangles.end(), vertex, vertex + call.vertexCount);
        if (call.mode == RL_QUADS)
            for (int quad = 0; quad + 3 < call.vertexCount; quad += 4)
                for (int corner : {0, 1, 2, 0, 2, 3}) triangles.push_back(vertex[quad + corner]);
        vertex += call.vertexCount + call.vertexAlignment;
    }
    glEnable(GL_RASTERIZER_DISCARD);        // trocar de lote descarrega o antigo, e este não é para desenhar
    rlSetRenderBatchActive(s_batch.vertexBuffer ? &s_batch : nullptr);
    glDisable(GL_RASTERIZER_DISCARD);

    m_vertices = (int)triangles.size();
    if (!m_vertices) return;
    Vector3 low = triangles[0], high = triangles[0];
    for (const Vector3& v : triangles) {
        low = Vector3Min(low, v);
        high = Vector3Max(high, v);
    }
    m_center = Vector3Scale(Vector3Add(low, high), 0.5f);
    m_radius = Vector3Distance(low, high)*0.5f;

    if (!m_vertex_array) {
        glGenVertexArrays(1, &m_vertex_array);
        glGenBuffers(1, &m_buffer);
    }
    glBindVertexArray(m_vertex_array);
    glBindBuffer(GL_ARRAY_BUFFER, m_buffer);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(triangles.size()*sizeof(Vector3)), triangles.data(), GL_STATIC_DRAW);
    const int position = s_shadow.locs[SHADER_LOC_VERTEX_POSITION];
    glVertexAttribPointer(position, 3, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(position);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void ShadowCache::draw(uint64_t key, const std::function<void()>& emit) {
    if (!m_recorded || key != m_key) record(emit);
    m_recorded = true;
    m_key = key;
    if (!m_vertices || !visible(m_center, m_radius)) return;
    bind_shadow_shader();
    glBindVertexArray(m_vertex_array);
    glDrawArrays(GL_TRIANGLES, 0, m_vertices);
    glBindVertexArray(0);
}

void begin_glow() {
    rlDrawRenderBatchActive();
    rlDisableDepthMask();
    use_batch_shader(s_glow);
    rlSetBlendMode(RL_BLEND_ADDITIVE);
    reset_batch_state();
}

void end_glow() { begin_pass(s_pass); }

Shader mesh_shader() {
    if (!s_active) return {rlGetShaderIdDefault(), rlGetShaderLocsDefault()};
    // UploadMesh deixa (0,0,1) como normal de quem não tem: zero manda o shader usar a do triângulo.
    glVertexAttrib3f(RL_DEFAULT_SHADER_ATTRIB_LOCATION_NORMAL, 0.0f, 0.0f, 0.0f);
    return s_pass == Pass::Shadow ? s_shadow : s_mesh;
}

float emissive_u(float level) { return s_active ? 4.0f*level : 0.0f; }

Vector3 to_linear(Vector3 c) {
    auto channel = [](float v) { return v <= 0.04045f ? v/12.92f : std::pow((v + 0.055f)/1.055f, 2.4f); };
    return {channel(c.x), channel(c.y), channel(c.z)};
}

// Mesma conta de from_display() em color.glsl.
Vector3 from_display(Vector3 srgb) {
    const Vector3 c = to_linear(srgb);
    auto invert = [](float v) {
        const float y = std::min(v, 0.97f), q = 1.0f - 0.983729f*y, p = 0.4329510f*y - 0.0245786f;
        return (p + std::sqrt(p*p + 4.0f*q*(0.238081f*y + 0.000090537f)))/(2.0f*q);
    };
    const float x = invert(0.64304f*c.x + 0.31119f*c.y + 0.04578f*c.z);
    const float y = invert(0.05927f*c.x + 0.93144f*c.y + 0.00929f*c.z);
    const float z = invert(0.00596f*c.x + 0.06393f*c.y + 0.93012f*c.z);
    return {std::max(1.76474f*x - 0.67578f*y - 0.08896f*z, 0.0f),
            std::max(-0.14703f*x + 1.16025f*y - 0.01322f*z, 0.0f),
            std::max(-0.03634f*x - 0.16244f*y + 1.19877f*z, 0.0f)};
}

Timings take_timings() {
    return {s_shadow_cpu.take_middle(), s_shadow_timer.take_middle(), s_scene_timer.take_middle(), s_post_timer.take_middle()};
}

}  // namespace gfx
