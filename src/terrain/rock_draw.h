#pragma once

#include "terrain/materials.h"
#include "terrain/rocks.h"

namespace terrain {

// Afloramentos (malha por bloco) e pedras soltas (instâncias dos modelos de assets/models/props).
class RockDraw {
public:
    void load();
    void unload();

    void resize(int blocks);                                    // esquece todos os blocos
    void set(int block, const Outcrops& outcrops, std::vector<Stone> stones);
    void clear(int block);

    // `reach`: até onde existe a malha de perto; os afloramentos somem no solo antes disso.
    void draw(gfx::Pass pass, Vector3 eye, float reach);
    size_t bytes() const;                                       // na placa, sem contar os modelos

private:
    struct Block {
        unsigned vertex_array = 0, buffers[2] = {};
        int vertices = 0, indices = 0;
        Vector3 center{};
        float radius = 0.0f;
        std::vector<Stone> stones;
        Vector3 stones_center{};
    };
    static constexpr int kModels = kPebbleModels + kBoulderModels, kLods = 3;
    struct Instance { float x, y, z, yaw, size, shade; };

    void draw_outcrops(bool shadow, float reach);
    void draw_stones(bool shadow, Vector3 eye, float reach);

    std::vector<Block> m_blocks;
    std::vector<const Block*> m_used;       // os poucos que têm pedra, entre milhares; vazia = refazer
    Model m_models[kModels]{};
    Program m_rock, m_rock_shadow, m_stone, m_stone_shadow;
    unsigned m_instances = 0;
    std::vector<Instance> m_buckets[kModels][kLods];
    std::vector<Instance> m_upload;         // todos em sequência, num envio só
    bool m_ready = false;
};

}  // namespace terrain
