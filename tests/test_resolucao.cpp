// Resolucao dinamica da cena (gfx/scale.h).

#include "test_framework.h"

#include "gfx/scale.h"

#include <cmath>

using gfx::DynamicScale;

// Placa de mentira: parte do custo nao depende da resolucao. Devolve quantas trocas houve.
static int play(DynamicScale& scale, float fixed_ms, float full_ms, int frames, float max_scale = 1.0f) {
    int changes = 0;
    for (int i = 0; i < frames; ++i) {
        const float s = scale.scale(max_scale);
        changes += scale.add(fixed_ms + full_ms*s*s, 14.0f, max_scale);
    }
    return changes;
}

TEST(resolucao, com_folga_fica_inteira) {
    DynamicScale scale;
    CHECK_EQ(play(scale, 2.0f, 8.0f, 2000), 0);
    CHECK_EQ(scale.scale(1.0f), 1.0f);
}

TEST(resolucao, desce_ate_caber_e_para) {
    DynamicScale scale;
    play(scale, 3.0f, 17.0f, 600);
    const float s = scale.scale(1.0f);
    CHECK(s < 0.90f);
    CHECK(s > 0.65f);
    CHECK(3.0f + 17.0f*s*s < 14.0f*1.05f);
    CHECK_EQ(play(scale, 3.0f, 17.0f, 5000), 0);        // histerese: nao fica indo e voltando
}

TEST(resolucao, respeita_os_limites) {
    DynamicScale scale;
    play(scale, 20.0f, 60.0f, 3000);
    CHECK_NEAR(scale.scale(1.0f), DynamicScale::kMin, 0.001f);
    play(scale, 0.5f, 2.0f, 20000, 0.80f);
    CHECK_NEAR(scale.scale(0.80f), 0.80f, 0.001f);
}

TEST(resolucao, sobe_quando_sobra_e_so_depois_de_um_tempo) {
    DynamicScale scale;
    play(scale, 3.0f, 30.0f, 1000);
    const float low = scale.scale(1.0f);
    CHECK_EQ(play(scale, 2.0f, 6.0f, 60), 0);
    CHECK_NEAR(scale.scale(1.0f), low, 0.001f);
    play(scale, 2.0f, 6.0f, 5000);
    CHECK_NEAR(scale.scale(1.0f), 1.0f, 0.001f);
}

// Orcamento de 14 ms depois de muitos quadros iguais: trabalho da placa, da thread que desenha e duracao do quadro.
static float budget_after(float gpu_ms, float cpu_ms, float frame_ms) {
    gfx::GpuShare share;
    for (int i = 0; i < 500; ++i) share.add(gpu_ms, cpu_ms, frame_ms, 14.0f);
    return share.budget(14.0f);
}

TEST(resolucao, orcamento_encolhe_quando_a_placa_para_entre_os_quadros) {
    CHECK_NEAR(budget_after(14.0f, 5.0f, 16.7f), 14.0f, 0.05f);      // placa cheia, quadro em dia
    CHECK_NEAR(budget_after(14.0f, 8.0f, 24.0f), 9.7f, 0.1f);        // 58% do quadro: cabem 9,7 ms em 16,7
    CHECK_NEAR(budget_after(6.0f, 8.0f, 33.3f), 14.0f*gfx::GpuShare::kLeast/gfx::GpuShare::kExpected, 0.1f);
}

TEST(resolucao, orcamento_nao_encolhe_por_culpa_do_processador_nem_do_monitor) {
    CHECK_NEAR(budget_after(9.0f, 24.0f, 25.0f), 14.0f, 0.05f);      // a thread que desenha nao para: o atraso e' dela
    CHECK_NEAR(budget_after(6.0f, 4.0f, 16.7f), 14.0f, 0.05f);       // em dia, esperando o monitor
}

TEST(resolucao, quadro_estourado_sozinho_nao_conta) {
    DynamicScale scale;
    for (int i = 0; i < 3000; ++i) scale.add(i % 5 == 0 ? 60.0f : 8.0f, 14.0f, 1.0f);
    CHECK_EQ(scale.scale(1.0f), 1.0f);
}
