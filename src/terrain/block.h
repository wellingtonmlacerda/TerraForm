#pragma once

#include "world.h"

#include <array>
#include <cstdint>
#include <vector>

// Um bloco de 32x32 colunas em dados, pronto para subir à placa. Tudo aqui é função pura de uma cópia
// das colunas (Region): roda em qualquer thread e em teste sem janela.
//
// NÍVEIS. O passo do nível k é 0,5 m * 2^k. O vértice de um nível é sempre um vértice da meia-grade de
// terrain_surface.h, com a mesma diagonal, então no nível 0 o pé toca onde o olho vê.
//   0 a 2  detalhe: malha própria do bloco, só perto da câmera
//   3 e 4  longe: 4 e 8 m, do mundo inteiro, sempre na placa
// Cada vértice guarda a altura que tem no nível seguinte ao último em que existe. O shader desliza de
// uma para a outra com a distância: a troca de nível acontece com as duas malhas idênticas.
namespace terrain {

constexpr int kBlockTiles = 32;
constexpr int kFineCells = 2*kBlockTiles;       // células de meia-grade por lado
constexpr int kFineLevels = 3, kLevels = 5;
constexpr int kFarCells = kFineCells >> kFineLevels;
constexpr int kMapMips = 6;                     // 32, 16, 8, 4, 2, 1

constexpr int grid_vertices(int cells) { return (cells + 1)*(cells + 1) + 4*(cells + 1); }   // com a saia
constexpr int kFineVertices = grid_vertices(kFineCells), kFarVertices = grid_vertices(kFarCells);

struct GroundVertex {
    float y;
    float coarse_y;             // altura no nível seguinte ao último em que este vértice existe
    int8_t normal[4];
    uint8_t gx, gz;             // meia-grade dentro do bloco
    uint8_t bx, bz;
};
static_assert(sizeof(GroundVertex) == 16, "GroundVertex fora do formato dos shaders");

// Índices de um bloco com `cells` células por lado, uma a cada `step`. A saia vem por último: quem não a
// quer (sombra) desenha só os `surface_count` primeiros.
struct Topology {
    std::vector<uint16_t> indices;
    int surface_count = 0;
};
Topology make_topology(int cells, int step);

// Cópia das colunas de um bloco e da margem que ele lê: a thread de trabalho nunca toca no mundo vivo.
class Region {
public:
    static constexpr int kMargin = 8;           // par: a diagonal da meia-grade não pode trocar de lado
    static constexpr int kSide = kBlockTiles + 2*kMargin;

    Region(const World& world, int bx, int bz);
    const World& columns() const { return m_columns; }
    int bx() const { return m_bx; }
    int bz() const { return m_bz; }
    int world_x(int column) const { return m_bx*kBlockTiles - kMargin + column; }
    int world_z(int row) const { return m_bz*kBlockTiles - kMargin + row; }

private:
    int m_bx, m_bz;
    World m_columns;
};

struct Ground {
    std::vector<GroundVertex> vertices;         // grade linha a linha em z, depois a saia
    float low = 0.0f, high = 0.0f;
    float steep_x = 0.0f, steep_z = 0.0f;       // a maior subida por metro em cada eixo
};
Ground build_fine_ground(const Region& region);
Ground build_far_ground(const Region& region);

// Superfície da água em triângulos soltos, no formato do solo: em coarse_y vai a fundura, negativa onde a
// margem aflora. Vazio se não há água. Só para perto; longe quem mostra a água é o material do solo.
std::vector<GroundVertex> build_water(const Region& region);

// Pedaço do bloco nos mapas do mundo inteiro (1 texel por coluna), com as reduções em sequência. São eles
// que dão cor e normal: por isso o solo tem a mesma cara em qualquer nível de malha.
constexpr int kMapTexels = 32*32 + 16*16 + 8*8 + 4*4 + 2*2 + 1;
struct Maps {
    std::array<uint32_t, kMapTexels> surface;   // normal x, normal z, oclusão, água
    std::array<uint32_t, kMapTexels> soil_a;    // areia, rocha, neve, gelo
    std::array<uint32_t, kMapTexels> soil_b;    // basalto, grama, barro, lava; o que falta para 1 é regolito
    std::array<uint8_t, kBlockTiles*kBlockTiles> floor;     // piso construído (FloorKind)
};
void build_maps(const Region& region, Maps& out);

enum class FloorKind : uint8_t { None, LandingPad, BuildSlot, BaseFloor, Planter };

// Coluna de lava, para as brasas e a fumaça.
struct LavaPoint {
    float x, y, z;
    enum Kind : uint8_t { Flow, Crater, Tip } kind;     // Tip: ponta do rio, onde a lava esfria
};
std::vector<LavaPoint> find_lava(const Region& region);

}  // namespace terrain
