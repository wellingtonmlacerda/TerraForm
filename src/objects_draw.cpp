#include "world_parts.h"

#include "blocks.h"
#include "camera.h"             // camera_occluder_alpha_for_tile
#include "math_core.h"
#include "prop_meshes.h"        // scrap_mesh_queue, scrap_mesh_flush
#include "render_primitives.h"
#include "terrain/terrain.h"
#include "terrain_surface.h"
#include "textures.h"
#include "game_clock.h"
#include "world.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace {

// A sombra e' gravada por quadrado deste lado: mexer num bloco regrava so' o dele.
constexpr int kCellTiles = 32;

struct ObjectTile {
    int tx, tz;
    float ground;
    Block object;               // Air: so' a pilha
    int stack;
};

struct Cell {
    int x = -1, z = -1;
    std::vector<ObjectTile> tiles;
    uint64_t content = 0;       // muda quando algum bloco do quadrado muda
    float low = 0.0f, high = 0.0f;      // alturas entre as quais cabe tudo
    gfx::ShadowCache shadow;
};
// Folga para o maior raio de visao: dois quadrados visiveis nunca disputam a mesma gaveta.
constexpr int kCacheSide = 24;
Cell s_cells[kCacheSide*kCacheSide];
std::vector<Cell*> s_near;              // os que tem o que desenhar, ao alcance
int s_center_x = 0, s_center_z = 0, s_radius2 = 0;

// Procurar em todas as colunas ao alcance custava 1 ms por quadro. Junto do jogador o quadrado e' relido sempre; os
// outros, um de cada kTurns por quadro: o que muda la' longe aparece em ate' 8 quadros.
constexpr int kAlwaysRead = 1, kTurns = 8;
unsigned s_turn = 0;
unsigned long long s_world = 0;         // World::identity do que esta' guardado

// Movel e' colisao invisivel (quem o desenha e' base_interior.cpp) e modulo tem modelo proprio
// (module_models.cpp).
bool drawn_here(Block b) { return b != Block::Air && !is_invisible_collider(b) && !is_module(b) && !terrain::draws(b); }

BlockTex textures_of(Block block) {
    BlockTex tex = block_tex(block);
    if (tex.is_water) {
        const int frame = (int)animation_cycle(4.0, 4.0);
        tex.top = tex.side = tex.bottom = (Tile)((int)Tile::Water0 + frame);
    }
    return tex;
}

struct Tint { float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f; };

Tint tint_of(Block block, const BlockTex& tex, int tz) {
    Tint t;
    if (!tex.uses_tint && !tex.transparent) return t;
    float r, g, b, a;
    block_color(block, tz, g_world->h, r, g, b, a);
    if (tex.uses_tint) { t.r = r; t.g = g; t.b = b; }
    if (tex.transparent) t.a = a;
    return t;
}

// Cada peca pertence a um passe so': a sombra ignora o que e' transparente, e o bloco entre a camera e
// o jogador desvanece mas continua projetando sombra.
bool belongs(gfx::Pass pass, float own_alpha, float occluder_alpha) {
    if (pass == gfx::Pass::Shadow) return own_alpha >= 1.0f;
    return (own_alpha*occluder_alpha < 1.0f) == (pass == gfx::Pass::Transparent);
}

void draw_object(const ObjectTile& o, gfx::Pass pass, float occluder) {
    const BlockTex tex = textures_of(o.object);
    const Tint t = tint_of(o.object, tex, o.tz);
    if (!belongs(pass, t.a, occluder)) return;
    const float x = (float)o.tx, z = (float)o.tz, a = t.a*occluder;
    if (o.object == Block::Water) {
        const float wave = 0.05f*std::sin(animation_cycle(2.0) + x*0.5f + z*0.3f);
        render_plane_3d_tex(x, o.ground - 0.18f + wave, z, 1.0f, tex.top, t.r, t.g, t.b, a);
    } else if (scrap_mesh_supported(o.object)) {
        scrap_mesh_queue(o.object, o.tx, o.tz, o.ground, t.r, t.g, t.b, a);
    } else {
        render_cube_3d_tex(x, o.ground + 0.5f, z, 1.0f, tex.top, tex.side, tex.bottom, t.r, t.g, t.b, a);
    }
}

// Bloco que ocupa a altura `y` na coluna vizinha (Air = nada ali).
Block stacked_at_height(int tx, int tz, float y) {
    if (!g_world->in_bounds(tx, tz)) return Block::Air;
    const int count = g_world->stack_height_at(tx, tz);
    if (count <= 0) return Block::Air;
    const float base = terrain_grid_y(*g_world, 2*tx, 2*tz) + get_block_height(object_block_at(*g_world, tx, tz));
    const int layer = (int)std::floor(y - base + 0.5f);
    return layer >= 0 && layer < count ? g_world->stack_block_at(tx, tz, layer) : Block::Air;
}

// Vidro nao tapa a parede atras dele, e colisao invisivel nao tapa nada.
bool hides_faces(Block b) {
    if (b == Block::Air || is_invisible_collider(b)) return false;
    const BlockTex tex = block_tex(b);
    return !tex.transparent && !tex.is_water;
}

// Pilha construida: um cubo por camada, so' com as faces que alguem pode ver. E' o que faz um volume
// macico custar a casca. O fundo assenta sempre em alguma coisa, entao nunca aparece.
void draw_stack(const ObjectTile& o, gfx::Pass pass, float occluder) {
    const float base = o.ground + get_block_height(o.object);
    for (int layer = 0; layer < o.stack; ++layer) {
        const Block block = g_world->stack_block_at(o.tx, o.tz, layer);
        if (block == Block::Air || is_invisible_collider(block)) continue;
        const BlockTex tex = textures_of(block);
        const Tint t = tint_of(block, tex, o.tz);
        if (!belongs(pass, t.a, occluder)) continue;

        const float y = base + (float)layer + 0.5f;
        uint8_t faces = kFaceAll & ~kFaceBottom;
        if (layer + 1 < o.stack && hides_faces(g_world->stack_block_at(o.tx, o.tz, layer + 1))) faces &= ~kFaceTop;
        // Na sombra gravada nao: a vizinha pode ser de outro quadrado e mudar sem este saber.
        if (pass != gfx::Pass::Shadow) {
            if (hides_faces(stacked_at_height(o.tx, o.tz + 1, y))) faces &= ~kFaceZPos;
            if (hides_faces(stacked_at_height(o.tx, o.tz - 1, y))) faces &= ~kFaceZNeg;
            if (hides_faces(stacked_at_height(o.tx - 1, o.tz, y))) faces &= ~kFaceXNeg;
            if (hides_faces(stacked_at_height(o.tx + 1, o.tz, y))) faces &= ~kFaceXPos;
        }
        if (faces)
            render_cube_3d_tex((float)o.tx, y, (float)o.tz, 1.0f, tex.top, tex.side, tex.bottom, t.r, t.g, t.b, t.a*occluder, faces);
    }
}

void draw_tiles(const Cell& cell, gfx::Pass pass) {
    rlSetTexture(g_tex_atlas);
    for (const ObjectTile& o : cell.tiles) {
        const float half = 0.5f*(float)(o.stack + 1);
        const int dx = o.tx - s_center_x, dz = o.tz - s_center_z;
        if (pass != gfx::Pass::Shadow && dx*dx + dz*dz > s_radius2) continue;
        if (!gfx::visible({(float)o.tx, o.ground + half, (float)o.tz}, half + 0.8f)) continue;
        const float occluder = camera_occluder_alpha_for_tile(o.tx, o.tz);
        if (drawn_here(o.object)) draw_object(o, pass, occluder);
        if (o.stack > 0) draw_stack(o, pass, occluder);
    }
    scrap_mesh_flush();
}

void read_cell(Cell& cell, int cx, int cz) {
    cell.x = cx;
    cell.z = cz;
    cell.tiles.clear();
    cell.content = 0;
    cell.low = 1e9f;
    cell.high = -1e9f;
    auto mix = [&cell](uint64_t value) { cell.content = (cell.content ^ value)*0x100000001B3ull; };
    mix(((uint64_t)cx << 32) | (uint64_t)cz);
    // O quadrado entra inteiro, mesmo com a borda alem do raio: assim andar nao muda o conteudo.
    for (int tz = cz*kCellTiles; tz < std::min(g_world->h, (cz + 1)*kCellTiles); ++tz) {
        for (int tx = cx*kCellTiles; tx < std::min(g_world->w, (cx + 1)*kCellTiles); ++tx) {
            const Block object = object_block_at(*g_world, tx, tz);
            const int stack = g_world->stack_height_at(tx, tz);
            if (!drawn_here(object) && stack <= 0) continue;
            const int height = g_world->height_at(tx, tz);
            // Bloco de água boia na superfície; o resto assenta no solo.
            float ground = 0.0f;
            if (object != Block::Water || !terrain_water_level(*g_world, (float)tx, (float)tz, ground))
                ground = terrain_grid_y(*g_world, 2*tx, 2*tz);
            cell.tiles.push_back({tx, tz, ground, object, stack});
            cell.low = std::min(cell.low, ground);
            cell.high = std::max(cell.high, ground + (float)stack + 1.5f);
            mix(((uint64_t)(uint16_t)height << 32) | ((uint64_t)object << 16) | (uint64_t)((tz - cz*kCellTiles)*kCellTiles + tx - cx*kCellTiles));
            mix((uint64_t)std::llround(ground*1000.0f));
            for (int layer = 0; layer < stack; ++layer) mix((uint64_t)g_world->stack_block_at(tx, tz, layer) + 1);
        }
    }
}

}  // namespace

void objects_collect(int center_x, int center_z, int radius) {
    s_near.clear();
    if (g_tex_atlas == 0) return;
    if (s_world != g_world->identity.number) {
        s_world = g_world->identity.number;
        for (Cell& cell : s_cells) cell.x = -1;
    }
    ++s_turn;
    const int x0 = std::max(0, center_x - radius), x1 = std::min(g_world->w - 1, center_x + radius);
    const int z0 = std::max(0, center_z - radius), z1 = std::min(g_world->h - 1, center_z + radius);
    for (int cz = z0/kCellTiles; cz <= z1/kCellTiles; ++cz) {
        for (int cx = x0/kCellTiles; cx <= x1/kCellTiles; ++cx) {
            const int drawer = (cz % kCacheSide)*kCacheSide + cx % kCacheSide;
            Cell& cell = s_cells[drawer];
            const bool close = std::max(std::abs(cx - center_x/kCellTiles), std::abs(cz - center_z/kCellTiles)) <= kAlwaysRead;
            if (close || cell.x != cx || cell.z != cz || (s_turn + (unsigned)drawer) % kTurns == 0) read_cell(cell, cx, cz);
            if (!cell.tiles.empty()) s_near.push_back(&cell);
        }
    }
    s_center_x = center_x;
    s_center_z = center_z;
    s_radius2 = radius*radius;
}

void objects_draw(gfx::Pass pass) {
    for (Cell* const near_cell : s_near) {
        Cell& cell = *near_cell;
        // Antes de tudo, tambem para nao gravar a sombra de quem a cascata nem alcanca: subindo de
        // jetpack entram dezenas de quadrados distantes de uma vez.
        const float side = (float)kCellTiles, half_height = 0.5f*(cell.high - cell.low);
        const Vector3 center{((float)cell.x + 0.5f)*side - 0.5f, cell.low + half_height, ((float)cell.z + 0.5f)*side - 0.5f};
        if (!gfx::visible(center, std::sqrt(0.5f*side*side + half_height*half_height) + 0.5f)) continue;
        if (pass == gfx::Pass::Shadow)
            cell.shadow.draw(cell.content, [&cell] { draw_tiles(cell, gfx::Pass::Shadow); });
        else
            draw_tiles(cell, pass);
    }
    rlSetTexture(rlGetTextureIdDefault());
}
