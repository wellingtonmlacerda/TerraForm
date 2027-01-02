#pragma once

#include "math_core.h"

#include <cstdint>
#include <vector>

struct World;

// Quais blocos precisam ser montados, e em que ordem. Só contas: quem monta são as threads e quem sobe à
// placa é terrain.cpp.
namespace terrain {

class Schedule {
public:
    struct Job { int block; uint32_t version; bool detail; };

    void reset(int world_columns, int world_rows);      // mundo trocado: nada do que existia vale
    void mark_dirty(int tx, int tz);                    // o solo desta coluna mudou

    // Os próximos blocos a montar, do mais perto para o mais longe, no máximo `count`. Ficam marcados como
    // em andamento até accept(). `detail_radius`: até onde o bloco tem malha de perto.
    std::vector<Job> next(Vec2 eye, float detail_radius, int count);

    // O bloco voltou. Se o solo mudou enquanto ele era montado, o resultado serve por ora e o bloco
    // continua na fila.
    void accept(int block, uint32_t version, bool detail);

    void refresh_detail();                              // a malha de perto de todos os blocos, também a que está em montagem
    void forget_detail(int block) { m_blocks[(size_t)block].detail = 0; }   // a malha de perto foi liberada

    int waiting(Vec2 eye, float detail_radius) const;   // quantos ainda faltam, com os em andamento
    int columns() const { return m_columns; }
    int rows() const { return m_rows; }
    int count() const { return (int)m_blocks.size(); }
    float distance(int block, Vec2 eye) const;          // do olho ao ponto mais perto do bloco, no plano

private:
    struct Block {
        uint32_t version = 1;       // sobe a cada mudança do solo
        uint32_t base = 0;          // versão que está nos mapas e na malha distante
        uint32_t detail = 0;        // versão que está na malha de perto; 0 = não há
        bool building = false;
    };
    // Chama `visit` com cada bloco desatualizado ou em montagem. São milhares, a cada quadro: só se mede a distância de
    // quem tem a malha de perto atrasada.
    template <class Visit> void each_pending(Vec2 eye, float detail_radius, const Visit& visit) const;

    std::vector<Block> m_blocks;
    int m_columns = 0, m_rows = 0;
};

}  // namespace terrain
