#include "gfx/gl.h"
#include "gfx/gfx.h"
#include "gfx/internal.h"
#include "gfx/invalid_pixels.h"
#include "user_paths.h"

#include <cmath>

namespace gfx::post {
namespace {

struct Target {
    unsigned fbo = 0, texture = 0;
    int width = 0, height = 0;
};

constexpr int kBloomLevels = 6;
constexpr float kBloomThreshold = 1.1f;     // já exposto: logo acima do branco do sol na areia
constexpr float kOcclusion = 0.9f;

Shader s_ssao{}, s_ssao_blur{}, s_bloom_down{}, s_bloom_up{}, s_composite{}, s_smooth{}, s_enlarge{};
int s_threshold_loc = -1, s_amount_loc = -1;
int s_brightness_loc = -1;
unsigned s_empty_vao = 0, s_depth = 0;
Target s_scene, s_image, s_smoothed, s_ao, s_ao_blurred, s_bloom[kBloomLevels];

struct Finish { int width = 0, height = 0; float bloom = 0.0f, vignette = 0.0f, brightness = 1.0f; };
Finish s_last;              // como o último quadro foi terminado

Target make_target(int width, int height, GLint format, GLenum layout, GLenum type) {
    Target target{0, 0, std::max(1, width), std::max(1, height)};
    glGenTextures(1, &target.texture);
    glBindTexture(GL_TEXTURE_2D, target.texture);
    glTexImage2D(GL_TEXTURE_2D, 0, format, target.width, target.height, 0, layout, type, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &target.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);
    return target;
}

void free_target(Target& target) {
    if (target.fbo) glDeleteFramebuffers(1, &target.fbo);
    if (target.texture) glDeleteTextures(1, &target.texture);
    target = {};
}

void free_targets() {
    free_target(s_scene);
    free_target(s_image);
    free_target(s_smoothed);
    free_target(s_ao);
    free_target(s_ao_blurred);
    for (Target& level : s_bloom) free_target(level);
    if (s_depth) glDeleteTextures(1, &s_depth);
    s_depth = 0;
}

void bind(int unit, unsigned texture) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, texture);
}

void fill(const Shader& shader, unsigned fbo, int width, int height) {
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, width, height);
    glUseProgram(shader.id);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

void fill(const Shader& shader, const Target& target) { fill(shader, target.fbo, target.width, target.height); }

void bloom_chain() {
    glUseProgram(s_bloom_down.id);
    glUniform1f(s_threshold_loc, kBloomThreshold);
    bind(0, s_scene.texture);
    fill(s_bloom_down, s_bloom[0]);
    glUniform1f(s_threshold_loc, 0.0f);
    for (int i = 1; i < kBloomLevels; ++i) {
        bind(0, s_bloom[i - 1].texture);
        fill(s_bloom_down, s_bloom[i]);
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    for (int i = kBloomLevels - 1; i > 0; --i) {
        bind(0, s_bloom[i].texture);
        fill(s_bloom_up, s_bloom[i - 1]);
    }
    glDisable(GL_BLEND);
}

}  // namespace

bool load() {
    s_ssao = load_shader("screen.vs", "ssao.fs");
    s_ssao_blur = load_shader("screen.vs", "ssao_blur.fs");
    s_bloom_down = load_shader("screen.vs", "bloom_down.fs");
    s_bloom_up = load_shader("screen.vs", "bloom_up.fs");
    s_composite = load_shader("screen.vs", "composite.fs");
    s_smooth = load_shader("screen.vs", "smooth.fs");
    s_enlarge = load_shader("screen.vs", "enlarge.fs");
    if (!s_ssao.id || !s_ssao_blur.id || !s_bloom_down.id || !s_bloom_up.id || !s_composite.id || !s_smooth.id || !s_enlarge.id) return false;
    s_threshold_loc = glGetUniformLocation(s_bloom_down.id, "uThreshold");
    s_amount_loc = glGetUniformLocation(s_composite.id, "uAmount");
    s_brightness_loc = glGetUniformLocation(s_composite.id, "uBrightness");
    glGenVertexArrays(1, &s_empty_vao);
    return true;
}

void unload() {
    free_targets();
    for (Shader* shader : {&s_ssao, &s_ssao_blur, &s_bloom_down, &s_bloom_up, &s_composite, &s_smooth, &s_enlarge}) {
        if (shader->id) UnloadShader(*shader);
        *shader = {};
    }
    if (s_empty_vao) glDeleteVertexArrays(1, &s_empty_vao);
    s_empty_vao = 0;
}

bool resize(int width, int height) {
    if (s_scene.width == width && s_scene.height == height) return s_scene.fbo != 0;
    free_targets();

    s_scene = make_target(width, height, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT);
    glGenTextures(1, &s_depth);
    glBindTexture(GL_TEXTURE_2D, s_depth);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, width, height, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, s_depth, 0);
    const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;

    s_image = make_target(width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    s_smoothed = make_target(width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    s_ao = make_target((width + 1) / 2, (height + 1) / 2, GL_RG16F, GL_RG, GL_HALF_FLOAT);
    s_ao_blurred = make_target(s_ao.width, s_ao.height, GL_RG16F, GL_RG, GL_HALF_FLOAT);
    for (int i = 0; i < kBloomLevels; ++i)
        s_bloom[i] = make_target(width >> (i + 1), height >> (i + 1), GL_R11F_G11F_B10F, GL_RGB, GL_HALF_FLOAT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);

    if (complete) return true;
    log_line("alvo HDR de %dx%d recusado pela placa", width, height);
    free_targets();
    s_scene.width = width;      // não tenta de novo a cada quadro no mesmo tamanho
    s_scene.height = height;
    return false;
}

unsigned scene_target() { return s_scene.fbo; }

void run(int window_width, int window_height, float bloom, float vignette, float brightness) {
    s_last = {window_width, window_height, bloom, vignette, brightness};
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glBindVertexArray(s_empty_vao);

    bind(1, s_depth);
    fill(s_ssao, s_ao);
    bind(2, s_ao.texture);
    fill(s_ssao_blur, s_ao_blurred);
    if (bloom > 0.0f) bloom_chain();

    bind(0, s_scene.texture);
    bind(2, s_ao_blurred.texture);
    bind(3, s_bloom[0].texture);
    glUseProgram(s_composite.id);
    // Cada nível da cadeia soma o seu: dividido pelo número deles, `bloom` é a parcela total.
    glUniform3f(s_amount_loc, kOcclusion, bloom / (float)kBloomLevels, vignette);
    glUniform1f(s_brightness_loc, brightness);
    fill(s_composite, s_image);

    // Procurar borda é caro: com a cena menor que a janela, faz-se isso no tamanho dela e só depois se amplia.
    bind(0, s_image.texture);
    if (s_image.width < window_width) {
        fill(s_smooth, s_smoothed);
        bind(0, s_smoothed.texture);
        fill(s_enlarge, 0, window_width, window_height);
    } else {
        fill(s_smooth, 0, window_width, window_height);
    }

    for (int unit = 3; unit >= 0; --unit) bind(unit, 0);
    glUseProgram(0);
    glBindVertexArray(0);
    glEnable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);      // é o que o rlgl acredita estar ativo
}

}  // namespace gfx::post

namespace gfx {

InvalidPixels invalid_pixels() {
    using post::s_scene;
    InvalidPixels found;
    if (!s_scene.fbo) return found;
    // Lido como está guardado, em meia precisão: convertido para float, o driver poderia trocar o que se procura.
    std::vector<uint16_t> halves((size_t)s_scene.width*(size_t)s_scene.height*4);
    glBindTexture(GL_TEXTURE_2D, s_scene.texture);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_HALF_FLOAT, halves.data());
    glBindTexture(GL_TEXTURE_2D, 0);

    constexpr uint16_t kSign = 0x8000, kExponent = 0x7C00, kFraction = 0x03FF;
    uint16_t brightest = 0;
    for (int y = s_scene.height - 1; y >= 0; --y) {         // a primeira linha da textura é a de baixo
        const uint16_t* row = &halves[(size_t)y*(size_t)s_scene.width*4];
        for (int x = 0; x < s_scene.width; ++x) {
            bool nan = false, infinite = false, negative = false;
            for (int channel = 0; channel < 3; ++channel) {
                const uint16_t half = row[4*x + channel];
                if ((half & kExponent) == kExponent) ((half & kFraction) ? nan : infinite) = true;
                else if ((half & kSign) && half != kSign) negative = true;
                else if (half != kSign) brightest = std::max(brightest, half);
            }
            if (!nan && !infinite && !negative) continue;
            ++(nan ? found.nan : infinite ? found.infinite : found.negative);
            if (found.x < 0) {
                found.x = x;
                found.y = s_scene.height - 1 - y;
            }
        }
    }
    const int exponent = brightest >> 10;
    found.brightest = std::ldexp((float)(brightest & kFraction) + (exponent ? 1024.0f : 0.0f), std::max(exponent, 1) - 25);
    return found;
}

void redraw_with(const std::vector<BadPixel>& bad) {
    using post::s_scene, post::s_last;
    if (!s_scene.fbo) return;
    rlDrawRenderBatchActive();
    glBindTexture(GL_TEXTURE_2D, s_scene.texture);
    for (const BadPixel& pixel : bad) {
        const uint16_t halves[4] = {pixel.half, pixel.half, pixel.half, pixel.half};
        glTexSubImage2D(GL_TEXTURE_2D, 0, pixel.x, s_scene.height - 1 - pixel.y, 1, 1, GL_RGBA, GL_HALF_FLOAT, halves);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    post::run(s_last.width, s_last.height, s_last.bloom, s_last.vignette, s_last.brightness);
}

}  // namespace gfx
