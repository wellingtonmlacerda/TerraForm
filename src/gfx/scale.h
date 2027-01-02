#pragma once

namespace gfx {

// Resolução da cena que cabe no tempo de placa: desce logo que estoura, sobe só quando sobra folga por
// alguns segundos. Só contas: quem mede e quem troca os alvos é gfx.cpp.
class DynamicScale {
public:
    static constexpr float kMin = 0.60f, kStep = 0.05f;

    // Um quadro medido na placa, em milissegundos. Verdadeiro = a escala mudou.
    bool add(float gpu_ms, float budget_ms, float max_scale);
    float scale(float max_scale) const;

private:
    static constexpr int kWindow = 24;      // quadros por decisão
    static constexpr int kSettle = 6;       // depois de uma troca ainda chegam medidas do tamanho antigo
    static constexpr int kCalm = 5;         // decisões folgadas seguidas antes de subir

    float m_scale = 1.0f;
    float m_samples[kWindow] = {};
    int m_count = -kSettle;                 // negativo = medidas a ignorar
    int m_calm = 0;
};

// Quanto do quadro a placa trabalha de fato. Onde ela divide a energia com o processador (notebooks), para entre um
// quadro e outro: 14 ms de trabalho viram 25 de quadro, e o orçamento tem de encolher na mesma proporção.
class GpuShare {
public:
    static constexpr float kExpected = 0.84f;   // com esta os orçamentos foram escolhidos: 14 ms num quadro de 16,7
    static constexpr float kLeast = 0.55f;      // até onde se acredita na medida: com vsync, um atraso à toa parece o dobro

    // Um quadro: trabalho da placa, trabalho da thread que desenha e duração, em milissegundos.
    void add(float gpu_ms, float cpu_ms, float frame_ms, float budget_ms);
    float budget(float budget_ms) const { return budget_ms*m_share/kExpected; }

private:
    static constexpr int kWindow = 48;
    float m_share = kExpected;
    float m_gpu = 0.0f, m_cpu = 0.0f, m_frame = 0.0f;
    int m_count = 0;
};

}  // namespace gfx
