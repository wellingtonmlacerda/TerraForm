#pragma once

#include "gfx/gfx.h"
#include "terrain/materials.h"
#include "terrain/plants.h"
#include "vegetation.h"

namespace terrain {

// Quando cada bloco do mundo desta montagem surgiu: quem já estava na anterior guarda a hora, o resto brota agora.
std::vector<double> sprout_times(const std::vector<PlantSpot>& old, const std::vector<double>& old_since,
                                 const std::vector<PlantSpot>& spots, double now);

// Plantas em lote: um desenho por espécie e nível de detalhe. O capim vai em fatias prontas da célula; o resto é
// escolhido um a um. O crescimento, o vento e a passagem entre níveis são contas do shader (plant.glsl).
class PlantDraw {
public:
    void load();
    void unload();

    void resize(int blocks);                    // esquece todos os blocos
    void set(int block, Plants plants, double now);
    void clear(int block);

    struct Scene {
        Vector3 eye{};
        float reach = 0.0f;                     // até onde existe a malha de perto
        int quality = 1;
        double now = 0.0;                       // relógio das animações
        const vegetation::Growth* growth = nullptr;
    };
    void draw(gfx::Pass pass, const Scene& scene);

    int triangles() const { return m_triangles; }       // no último passe opaco
    size_t bytes() const;                       // na placa

private:
    static constexpr int kLods = 3;
    struct Block {
        Plants plants;
        std::vector<double> since;              // de cada bloco do mundo: quando surgiu à vista do jogador
        std::array<Vector2, (size_t)(kCellsPerSide*kCellsPerSide)> cell_height{};   // baixo e alto do tapete
        std::array<Plants::Run, (size_t)kPlantCount> loose{};       // fatia de cada espécie em plants.loose
        Vector3 low{}, high{};                  // do que não é tapete
        bool any = false, seen = false;
    };
    // As plantas de um passe, já na placa. Escolhidas com folga, servem até a câmera sair dela.
    struct List {
        unsigned buffer = 0;
        std::array<std::array<int, kLods>, (size_t)kPlantCount> counts{};
        std::array<Vector4, 6> planes{};
        Vector3 eye{};
        float reach = 0.0f;
        int quality = -1, grown = -1;           // de 0 a 255; -1 = nada brota, 256 = com manchas
        uint64_t revision = 0;
        bool sprouting = false;                 // algo ainda cresce à vista: refaz a cada quadro
    };
    bool fresh(const List& list, const Scene& scene, int grown) const;
    bool visible(Vector3 center, float radius, float away) const;
    void rebuild(List& list, const Scene& scene, bool shadow, int grown);
    void collect_carpet(const Block& block, int index, const Scene& scene);
    void collect_loose(const Block& block, const Scene& scene, bool shadow, float nearest);
    void pick(const PlantSpot& spot, const Scene& scene, bool shadow, float grown);

    std::vector<Block> m_blocks;
    Model m_models[kPlantCount]{};
    Program m_solid, m_cutout, m_shadow, m_shadow_cutout;
    unsigned m_texture = 0;
    // O que passa de um quadro para o outro é de cada vista: com a tela dividida, uma destas por jogador.
    struct View {
        std::array<List, 1 + gfx::kCascades> lists{};   // a câmera e cada cascata de sombra
        int cascade = 0;
    };
    View m_view;
    uint64_t m_revision = 1;                    // muda com os blocos
    size_t m_model_bytes = 0;
    std::vector<PlantSpot> m_buckets[kPlantCount][kLods];
    std::vector<PlantSpot> m_upload;
    float m_reach[kPlantCount]{};                   // alcance no passe em curso
    int m_grown = -1, m_triangles = 0;
    bool m_sprouting = false;
    bool m_ready = false;
};

}  // namespace terrain
