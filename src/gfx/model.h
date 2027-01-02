#pragma once

#include "anim/skeleton.h"
#include "gfx/gfx.h"

#include <cstdint>
#include <string>
#include <vector>

// Modelo GLB com esqueleto, níveis de detalhe e encaixes, no formato de tools/characters/README.md. A pele é
// calculada na placa. Uso, para o jogador, uma criatura ou um objeto articulado:
//
//     static gfx::Model s_model;
//     s_model.load("characters/stalker");                 // uma vez; se falhar, ready() fica falso
//     ...monta anim::Pose e leva a anim::Joint world[] com anim::to_model...
//     s_model.draw(pass, posicao, world, aparencia, nivel);
namespace gfx {

struct ModelVertex {
    Vector3 position, normal;
    float material, wear;
    uint8_t color[4];                       // sRGB; a = oclusão
    uint8_t bones[4];
    uint8_t weights[4];
};

// O arquivo já lido, ainda sem nada na placa.
struct ModelData {
    struct Level {
        std::vector<ModelVertex> vertices;
        std::vector<uint32_t> indices;    };
    anim::Skeleton skeleton;
    std::vector<Level> levels;              // lod0, lod1...
};
bool read_model(const std::string& path, ModelData& out, std::string& error);
// Peça fechada nunca mostra o avesso, e a placa pode pular as faces de trás dela; folha solta (alça, aba) mostra.
// Passa os triângulos das fechadas para o começo e devolve quantos índices são.
int closed_parts_first(const std::vector<ModelVertex>& vertices, std::vector<uint32_t>& indices);

// O que muda de um quadro para o outro na aparência.
struct ModelLook {
    float dust = 0.0f;                      // 0..1, além do desgaste que já vem no modelo
    float frost = 0.0f;
    float scorch = 0.0f;                    // dano: fuligem
    float glow = 1.0f;                      // brilho das partes emissivas
};

class Model {
public:
    bool load(const char* name);            // assets/models/<name>.glb
    void unload();
    bool ready() const { return !m_levels.empty(); }
    const anim::Skeleton& skeleton() const { return m_skeleton; }
    int levels() const { return (int)m_levels.size(); }

    // No passe atual. `bones` saem de anim::to_model, já com o giro do personagem, relativos a `origin`.
    void draw(Pass pass, Vector3 origin, const anim::Joint* bones, const ModelLook& look, int level = 0) const;

private:
    struct Level {
        unsigned vertex_array = 0, buffers[2] = {};
        int index_count = 0, closed = 0;    // `closed`: índices, do começo, que são de peças fechadas
    };
    anim::Skeleton m_skeleton;
    std::vector<Level> m_levels;
};

// Libera os shaders compartilhados. Depois de unload() de todos os modelos.
void shutdown_models();

}  // namespace gfx
