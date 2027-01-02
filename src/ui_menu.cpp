#include "ui_menu.h"

#include "actions.h"
#include "audio.h"
#include "campaign/campaign.h"
#include "ui/hud.h"             // avisar
#include "ui/menu_state.h"
#include "ui/ui_canvas.h"

#include "camera.h"
#include "config_io.h"
#include "game_state.h"
#include "input.h"
#include "math_core.h"
#include "modules_building.h"
#include "player_physics.h"
#include "rumble.h"
#include "save_load.h"
#include "session_state.h"
#include "win32_platform.h"
#include "world.h"
#include "world_slots.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

extern float g_day_time;
extern MiniMapRuntime g_minimap;
extern bool g_show_build_menu;
extern int g_base_x;
extern int g_base_y;
extern bool g_mouse_left_clicked;
extern GameSettings g_settings;
extern bool g_quit;

namespace ui {

EstadoMenu g_menu;
SESSION_STATE(g_menu);
std::vector<Area> g_areas;

float escala_menu() { return g_settings.ui_scale; }

bool progresso_nao_salvo() { return g_day_time != g_menu.salvo_em; }

Tela tela_atual() {
    if (g_menu.carregamento >= 0.0f) return Tela::Carregamento;
    if (g_menu.config_no_titulo || g_state == GameState::Settings) return Tela::Configuracoes;
    if (g_menu.mundos_aberto) return Tela::Mundos;
    if (g_state == GameState::Paused) return g_menu.sem_controle ? Tela::SemControle : Tela::Pausa;
    if (g_state == GameState::Dead) return Tela::Morte;
    return Tela::Titulo;
}

std::vector<ItemMenu> itens_da_tela(Tela tela) {
    if (tela == Tela::Titulo) {
        std::vector<ItemMenu> itens = {{Acao::Novo, "Novo mundo"}, {Acao::Carregar, "Carregar mundo"},
                                       {Acao::Configuracoes, "Configurações"}, {Acao::Sair, "Sair do jogo"}};
        if (mundo_mais_recente(g_menu.mundos) >= 0) itens.insert(itens.begin(), {Acao::Continuar, "Continuar"});
        return itens;
    }
    if (tela == Tela::Pausa) {
        return {{Acao::Continuar, "Continuar"}, {Acao::Salvar, "Salvar jogo"}, {Acao::Carregar, "Carregar jogo"},
                {Acao::Configuracoes, "Configurações"}, {Acao::MenuPrincipal, "Menu principal"}};
    }
    if (tela == Tela::Morte) {
        return {{Acao::Retornar, "Voltar ao último ponto"}, {Acao::Carregar, "Carregar jogo"},
                {Acao::MenuPrincipal, "Menu principal"}};
    }
    if (tela == Tela::SemControle) {
        return {{Acao::Continuar, g_menu.controle_voltou ? "Continuar" : "Continuar com teclado e mouse"},
                {Acao::Configuracoes, "Configurações"}, {Acao::MenuPrincipal, "Menu principal"}};
    }
    return {};
}

std::vector<Ajuste> ajustes(int aba) {
    GameSettings& s = g_settings;
    auto opcao = [](const char* rotulo, const char* ajuda, std::vector<const char*> nomes, int* i) {
        return Ajuste{rotulo, ajuda, std::move(nomes), nullptr, i};
    };
    auto chave = [](const char* rotulo, const char* ajuda, const char* nao, const char* sim, bool* b) {
        return Ajuste{rotulo, ajuda, {nao, sim}, b};
    };
    auto regua_ = [](const char* rotulo, const char* ajuda, float* f, float min, float max, float passo) {
        return Ajuste{rotulo, ajuda, {}, nullptr, nullptr, f, min, max, passo};
    };
    if (aba == kAbaJogo) {
        return {
            opcao("Dificuldade", "Define o quanto Marte cobra de você.", {"Fácil", "Normal", "Difícil"}, &s.difficulty),
            regua_("Sensibilidade do mouse", "Quanto mais marcas acesas, mais rápido o mouse gira a câmera.",
                   &s.camera_sensitivity, 0.06f, 0.50f, 0.02f),
            chave("Inverter eixo vertical do mouse", "Mover o mouse para cima passa a olhar para baixo.", "Não", "Sim", &s.invert_y),
            chave("Girar câmera sempre com o mouse", "Desligado, o mouse só gira a câmera com o botão do meio pressionado.",
                  "Desligado", "Ligado", &s.mouse_look_always),
            opcao("Foco no alvo", "Ao mirar: Leve vira para a criatura mais perto; Forte vira e acompanha. Desligado só aproxima.",
                  {"Desligado", "Leve", "Forte"}, &s.target_focus),
            chave("Tremor de câmera", "A câmera treme com impactos fortes.", "Desligado", "Ligado", &s.camera_shake),
            chave("Interface na tela", "Automática mostra cada informação só quando ela importa.", "Automática",
                  "Sempre visível", &s.hud_always_visible),
            opcao("Legendas", "Tamanho das falas na tela.", {"Desligadas", "Normais", "Grandes"}, &s.subtitles),
        };
    }
    if (aba == kAbaVideo) {
        return {
            opcao("Qualidade gráfica", "Muda a nitidez da imagem e o alcance das sombras.", {"Baixa", "Média", "Alta"},
                  &s.graphics_quality),
            chave("Tela cheia", "Ocupa o monitor inteiro.", "Não", "Sim", &s.fullscreen),
            chave("Sincronia vertical", "Evita cortes na imagem ao girar a câmera.", "Desligada", "Ligada", &s.vsync),
            regua_("Brilho", "Clareia ou escurece a imagem.", &s.brightness, 0.5f, 1.5f, 0.1f),
            regua_("Escala da interface", "Muda o tamanho de textos, ícones e mostradores. De 75% a 150%.",
                   &s.ui_scale, 0.75f, 1.5f, 0.05f),
            chave("Iluminação", "Luzes dinâmicas de lâmpadas, lava e tiros.", "Desligada", "Ligada", &s.lighting_enabled),
            chave("Sombras", "Sombras projetadas pelas luzes.", "Desligadas", "Ligadas", &s.lighting_shadows_enabled),
            regua_("Clarão das luzes", "Brilho em volta das fontes de luz.", &s.lighting_bloom_intensity, 0.0f, 1.0f, 0.05f),
            regua_("Vinheta", "Escurece os cantos da tela.", &s.lighting_vignette_intensity, 0.0f, 0.6f, 0.05f),
        };
    }
    if (aba == kAbaAudio) {
        // Passo de 2% no volume (pedido do jogador: os 10% de antes eram grossos demais).
        const char* ajuda = "Cada marca vale 2%. Segure para ir mais rápido.";
        return {
            chave("Música", ajuda, "Desligada", "Ligada", &s.music_enabled),
            regua_("Volume da música", ajuda, &s.music_volume, 0.0f, 1.0f, 0.02f),
            chave("Efeitos sonoros", ajuda, "Desligados", "Ligados", &s.sfx_enabled),
            regua_("Volume dos efeitos", ajuda, &s.sfx_volume, 0.0f, 1.0f, 0.02f),
            chave("Narração", "As falas da história em voz alta. As legendas não mudam.", "Desligada", "Ligada", &s.narration_enabled),
            regua_("Volume da narração", ajuda, &s.narration_volume, 0.0f, 1.0f, 0.02f),
        };
    }
    if (aba == kAbaControle) {
        return {
            regua_("Sensibilidade da câmera", "Quanto mais marcas acesas, mais rápido o analógico direito gira a câmera.",
                   &s.pad_sensitivity, 0.5f, 2.0f, 0.1f),
            regua_("Sensibilidade ao mirar", "Vale com a pistola apontada. Mais baixa ajuda a acertar de longe.",
                   &s.pad_aim_sensitivity, 0.5f, 2.0f, 0.1f),
            chave("Inverter eixo vertical", "Com Sim, empurrar o analógico para cima passa a olhar para baixo.", "Não", "Sim",
                  &s.pad_invert_y),
            regua_("Vibração", "Em 0% o controle não vibra. Ao mudar, ele dá uma amostra.", &s.pad_vibration, 0.0f, 1.0f, 0.1f),
            regua_("Zona morta", "Se a câmera anda sozinha com o analógico solto, aumente até ela parar.", &s.pad_dead_zone,
                   0.0f, 0.40f, 0.02f),
            opcao("Desenho dos botões", "Troque se os botões na tela não forem os do seu controle.",
                  {"Automático", "Xbox", "PlayStation"}, &s.pad_glyphs),
        };
    }
    return {};
}

namespace {

// ---- Entrada: borda e repeticao (350 ms, depois a cada 80 ms; 30 ms apos 1,5 s) ----
struct Toque {
    Act acao;
    bool baixa = false;
    bool apertou = false;
    bool repete = false;
    float segurada = 0.0f, proxima = 0.0f;

    void ler(float dt) {
        const bool agora = act_down(acao);
        apertou = agora && !baixa;
        repete = apertou;
        if (apertou) {
            segurada = 0.0f;
            proxima = 0.35f;
        } else if (agora) {
            segurada += dt;
            if (segurada >= proxima) {
                repete = true;
                proxima += segurada >= 1.5f ? 0.03f : 0.08f;
            }
        }
        baixa = agora;
    }
};

struct Entrada {
    Toque cima{Act::Up}, baixo{Act::Down}, esquerda{Act::Left}, direita{Act::Right};
    Toque confirmar{Act::Confirm}, voltar{Act::Back}, pausa{Act::Pause}, aba_antes{Act::TabLeft}, aba_depois{Act::TabRight};
    Toque apagar{Act::Erase}, salvar{Act::QuickSave}, carregar{Act::QuickLoad};
    Vec2 mouse{};
    int arrastando = -1;     // linha cuja regua esta sendo arrastada
};
Entrada g_entrada;
SESSION_STATE(g_entrada);

void avisar(const char* texto) {
    g_menu.aviso = texto;
    g_menu.aviso_tempo = 3.0f;
}

bool carregar_mundo(int slot) {
    const std::string caminho = world_slot_path(slot);
    if (!file_exists(caminho) && !file_exists(world_slot_backup_path(slot))) {
        avisar("Nenhum mundo salvo ainda.");
        return false;
    }
    bool da_copia = false;
    if (!load_game(caminho.c_str(), &da_copia)) {
        avisar("Não deu para carregar este mundo.");
        return false;
    }
    campaign::after_load();
    // O save guarda a sensibilidade de quando foi gravado; vale a das configuracoes.
    g_camera.sensitivity = g_settings.camera_sensitivity;
    g_state = GameState::Playing;
    g_menu.mundos_aberto = false;
    g_menu.mundo_atual = slot;
    g_menu.salvo_em = g_day_time;
    if (da_copia) ui::avisar("O último salvamento estava danificado. Voltamos ao anterior.");
    else ui::avisar("Jogo carregado.");
    return true;
}

void salvar_mundo() {
    if (save_game(world_slot_path(g_menu.mundo_atual).c_str())) {
        g_menu.salvo_em = g_day_time;
        g_menu.mundos = ler_mundos();
        avisar("Jogo salvo.");
    } else {
        avisar("Não deu para salvar. Tente de novo.");
    }
}

void abrir_mundos(bool novo) {
    g_menu.mundos = ler_mundos();
    g_menu.mundos_aberto = true;
    g_menu.mundos_novo = novo;
    int foco = std::max(0, mundo_mais_recente(g_menu.mundos));
    if (novo) {
        const auto vazio = std::find_if(g_menu.mundos.begin(), g_menu.mundos.end(),
                                        [](const Mundo& m) { return !m.existe; });
        if (vazio != g_menu.mundos.end()) foco = (int)(vazio - g_menu.mundos.begin());
        else avisar("Os 5 espaços estão cheios. Apague um mundo.");
    }
    g_menu.foco_mundo = foco;
    g_menu.marca = (float)foco;
}

void executar(Acao acao) {
    play_ui_sound(UiSound::Confirm);
    switch (acao) {
        case Acao::Continuar:
            if (g_state == GameState::Paused) g_state = GameState::Playing;
            else carregar_mundo(mundo_mais_recente(g_menu.mundos) + 1);
            g_menu.sem_controle = false;
            break;
        case Acao::Novo: abrir_mundos(true); break;
        case Acao::Carregar: abrir_mundos(false); break;
        case Acao::Configuracoes:
            if (g_state == GameState::Paused) g_state = GameState::Settings;
            else g_menu.config_no_titulo = true;
            break;
        case Acao::Sair: g_quit = true; break;
        case Acao::Salvar: salvar_mundo(); break;
        case Acao::MenuPrincipal:
            // Na morte nao ha o que perder que o jogador queira: o confirmar e' so' da pausa.
            if (g_state == GameState::Paused && progresso_nao_salvo() && g_menu.confirmar != (int)acao) {
                g_menu.confirmar = (int)acao;
                break;
            }
            g_menu.sem_controle = false;
            g_state = GameState::Menu;
            g_menu.foco_titulo = 0;
            g_menu.mundos = ler_mundos();
            break;
        case Acao::Retornar:
            if (file_exists(world_slot_path(g_menu.mundo_atual))) {
                if (carregar_mundo(g_menu.mundo_atual)) campaign::after_return();
            } else {
                respawn_player_at_base("resgate");
                g_state = GameState::Playing;
                ui::avisar("Você voltou à base.");
            }
            break;
    }
}

void confirmar_mundo() {
    const int i = g_menu.foco_mundo;
    if (i < 0 || i >= (int)g_menu.mundos.size()) return;
    const bool existe = g_menu.mundos[i].existe;
    play_ui_sound(existe == g_menu.mundos_novo ? UiSound::Denied : UiSound::Confirm);
    if (g_menu.mundos_novo) {
        if (existe) return;   // novo mundo so' ocupa espaco vazio
        g_menu.mundos_aberto = false;
        g_menu.mundo_atual = i + 1;
        g_menu.salvo_em = -1.0f;
        start_new_world(world_seed_now());
        return;
    }
    if (!existe) return;
    if (g_state == GameState::Paused && progresso_nao_salvo() && g_menu.confirmar != i) {
        g_menu.confirmar = i;
        return;
    }
    carregar_mundo(i + 1);
}

void apagar_mundo(int i) {
    std::error_code erro;
    std::filesystem::remove(world_slot_path(i + 1), erro);
    // Se o principal ficou, a copia tambem fica.
    if (!erro) std::filesystem::remove(world_slot_backup_path(i + 1), erro);
    if (erro) avisar("Não deu para apagar o mundo. Tente de novo.");
    g_menu.mundos = ler_mundos();
}

void aplicar() {
    play_ui_sound(UiSound::Focus);
    apply_game_settings();
    save_game_settings();
}

int valor_opcao(const Ajuste& a) { return a.b ? (*a.b ? 1 : 0) : *a.i; }

void escolher_opcao(const Ajuste& a, int v) {
    v = std::clamp(v, 0, (int)a.opcoes.size() - 1);
    if (v == valor_opcao(a)) return;
    if (a.b) *a.b = v != 0;
    else *a.i = v;
    aplicar();
}

void definir_regua(const Ajuste& a, float v) {
    // Contas em passos inteiros: somar 0,02 em sequencia acumularia erro.
    v = std::clamp(std::round(v / a.passo) * a.passo, a.min, a.max);
    if (std::fabs(v - *a.f) < 1e-4f) return;
    *a.f = v;
    aplicar();
    if (a.f == &g_settings.pad_vibration) rumble(Rumble::Sample);
}

void ajustar(const Ajuste& a, int sentido) {
    if (a.opcoes.empty()) definir_regua(a, *a.f + sentido * a.passo);
    else escolher_opcao(a, valor_opcao(a) + sentido);
}

int& foco_da_tela(Tela t) {
    if (t == Tela::Titulo) return g_menu.foco_titulo;
    if (t == Tela::Pausa) return g_menu.foco_pausa;
    if (t == Tela::Morte) return g_menu.foco_morte;
    if (t == Tela::Mundos) return g_menu.foco_mundo;
    if (t == Tela::SemControle) return g_menu.foco_unico;
    return g_menu.foco_config[g_menu.aba];
}

int linhas_da_tela(Tela t) {
    if (t == Tela::Mundos) return (int)g_menu.mundos.size();
    if (t == Tela::Configuracoes) return (int)ajustes(g_menu.aba).size();
    return (int)itens_da_tela(t).size();
}

void mover_foco(Tela t, int novo) {
    int& foco = foco_da_tela(t);
    if (novo == foco) return;
    play_ui_sound(UiSound::Focus);
    foco = novo;
    g_menu.confirmar = -1;
    g_menu.segurando_apagar = 0.0f;
    // A contagem nao passa para outro mundo: so' recomeca depois de soltar.
    g_menu.apagar_travado = g_entrada.apagar.baixa;
}

void voltar(Tela t) {
    play_ui_sound(UiSound::Back);
    if (t == Tela::Configuracoes) {
        if (g_menu.config_no_titulo) g_menu.config_no_titulo = false;
        else g_state = GameState::Paused;
    } else if (t == Tela::Mundos) {
        g_menu.mundos_aberto = false;
    } else if (t == Tela::SemControle) {
        g_menu.sem_controle = false;    // para a pausa de sempre, de onde da' para salvar e sair
    } else if (t == Tela::Pausa) {
        g_state = GameState::Playing;
    }
}

const Area* area_sob(Vec2 p) {
    for (const Area& a : g_areas) {
        if (CheckCollisionPointRec({p.x, p.y}, a.r)) return &a;
    }
    return nullptr;
}

void arrastar_regua(const std::vector<Ajuste>& linhas, Vec2 p) {
    for (const Area& a : g_areas) {
        if (a.alvo != Alvo::Regua || a.indice != g_entrada.arrastando) continue;
        const Ajuste& l = linhas[a.indice];
        definir_regua(l, l.min + std::clamp((p.x - a.r.x) / a.r.width, 0.0f, 1.0f) * (l.max - l.min));
    }
}

void clicar_opcao(Tela t, const Area& a, const std::vector<Ajuste>& linhas) {
    mover_foco(t, a.indice);
    if (t == Tela::Configuracoes && a.indice < (int)linhas.size()) escolher_opcao(linhas[a.indice], a.valor);
    if (t == Tela::Configuracoes && g_menu.aba == kAbaBotoes) g_menu.vista_botoes = a.valor;
    if (t == Tela::Mundos) {
        g_settings.difficulty = a.valor;
        aplicar();
    }
}

void clicar(Tela t, const Area& a, const std::vector<Ajuste>& linhas, bool na_linha) {
    if (a.alvo == Alvo::Aba) {
        g_menu.aba = a.indice;
    } else if (a.alvo == Alvo::Regua && a.indice < (int)linhas.size()) {
        mover_foco(t, a.indice);
        if (a.valor) ajustar(linhas[a.indice], a.valor);   // setas
        else g_entrada.arrastando = a.indice;
    } else if (a.alvo == Alvo::Opcao) {
        clicar_opcao(t, a, linhas);
    } else if (na_linha) {
        mover_foco(t, a.indice);
        if (t == Tela::Mundos) confirmar_mundo();
        else if (t != Tela::Configuracoes) executar(itens_da_tela(t)[a.indice].acao);
    }
}

void usar_mouse(Tela t) {
    const Vec2 m = mouse_position();
    const float s = (IsWindowReady() ? GetScreenHeight() : 1080) / 1080.0f * escala_menu();
    const Vec2 p{m.x / s, m.y / s};
    const bool moveu = m.x != g_entrada.mouse.x || m.y != g_entrada.mouse.y;
    g_entrada.mouse = m;
    const bool clicou = g_mouse_left_clicked;
    g_mouse_left_clicked = false;
    if (!mouse_button_down(MOUSE_BUTTON_LEFT)) g_entrada.arrastando = -1;
    // Quem usa o controle nao ve a seta: um esbarrao no mouse nao pode levar o foco embora.
    if (uses_pad()) {
        g_entrada.arrastando = -1;
        return;
    }

    const std::vector<Ajuste> linhas = t == Tela::Configuracoes ? ajustes(g_menu.aba) : std::vector<Ajuste>{};
    if (g_entrada.arrastando >= 0 && g_entrada.arrastando < (int)linhas.size()) {
        arrastar_regua(linhas, p);
        return;
    }

    const Area* a = area_sob(p);
    if (!a) return;
    const bool na_linha = a->alvo != Alvo::Aba && a->indice < linhas_da_tela(t);
    if (moveu && na_linha) mover_foco(t, a->indice);
    if (clicou) clicar(t, *a, linhas, na_linha);
}

// ---- Um quadro de teclado e controle nos menus ----
void ler_toques(float dt) {
    Entrada& e = g_entrada;
    for (Toque* t : {&e.cima, &e.baixo, &e.esquerda, &e.direita, &e.confirmar, &e.voltar, &e.pausa, &e.aba_antes,
                     &e.aba_depois, &e.apagar, &e.salvar, &e.carregar}) {
        t->ler(dt);
    }
}

// Ao pausar ou morrer de novo, o menu recomeca do primeiro item.
void recomecar_menu() {
    g_menu.foco_pausa = g_menu.foco_morte = 0;
    g_menu.mundos_aberto = false;
    g_menu.sem_controle = false;
    g_menu.tela_anterior = Tela::Titulo;
    g_menu.idade = 0.0f;
}

void acompanhar_tela(Tela tela, float dt) {
    if (tela != g_menu.tela_anterior) {
        g_menu.tela_anterior = tela;
        g_menu.idade = 0.0f;
        g_menu.confirmar = -1;
        g_menu.segurando_apagar = 0.0f;
        g_menu.apagar_travado = g_entrada.apagar.baixa;
        g_menu.aviso_tempo = g_menu.mundos_novo && tela == Tela::Mundos ? g_menu.aviso_tempo : 0.0f;
        g_menu.marca = (float)foco_da_tela(tela);
        g_areas.clear();
    }
    g_menu.idade += dt;
    g_menu.marca += (foco_da_tela(tela) - g_menu.marca) * std::min(1.0f, dt / 0.03f);
}

// Salvar e carregar rapidos da pausa. true = carregou (ou pediu confirmacao) e o quadro acabou.
bool atalhos_da_pausa() {
    if (g_entrada.salvar.apertou) salvar_mundo();
    if (!g_entrada.carregar.apertou) return false;
    // Destrutivo nunca no primeiro toque, tambem pelo atalho.
    constexpr int kF9 = 100;
    if (progresso_nao_salvo() && g_menu.confirmar != kF9) {
        g_menu.confirmar = kF9;
        avisar("O que não foi salvo se perde. Confirme de novo para carregar.");
    } else {
        carregar_mundo(g_menu.mundo_atual);
    }
    return true;
}

bool usar_atalhos(Tela tela) {
    const Entrada& e = g_entrada;
    if (e.voltar.apertou || (tela == Tela::Pausa && e.pausa.apertou)) {
        voltar(tela);
        return true;
    }
    if (tela == Tela::Pausa && atalhos_da_pausa()) return true;
    if (tela == Tela::Titulo && e.carregar.apertou) {
        carregar_mundo(mundo_mais_recente(g_menu.mundos) + 1);
        return true;
    }
    if (tela == Tela::Configuracoes && (e.aba_antes.apertou || e.aba_depois.apertou)) {
        g_menu.aba = (g_menu.aba + (e.aba_depois.apertou ? 1 : kAbas - 1)) % kAbas;
    }
    return false;
}

void usar_ajustes(Tela tela, int lado) {
    const std::vector<Ajuste> linhas = ajustes(g_menu.aba);
    const int foco = foco_da_tela(tela);
    if (foco >= (int)linhas.size()) return;
    if (lado) ajustar(linhas[foco], lado);
    else if (g_entrada.confirmar.apertou && !linhas[foco].opcoes.empty()) {
        escolher_opcao(linhas[foco], (valor_opcao(linhas[foco]) + 1) % (int)linhas[foco].opcoes.size());
    }
}

void usar_mundos(int lado, float dt) {
    const Entrada& e = g_entrada;
    const int i = g_menu.foco_mundo;
    const bool existe = i < (int)g_menu.mundos.size() && g_menu.mundos[i].existe;
    if (g_menu.mundos_novo && !existe && lado) {
        g_settings.difficulty = std::clamp(g_settings.difficulty + lado, 0, 2);
        aplicar();
    }
    // Apagar e' destrutivo: exige segurar.
    if (!e.apagar.baixa) g_menu.apagar_travado = false;
    g_menu.segurando_apagar = existe && e.apagar.baixa && !g_menu.apagar_travado ? g_menu.segurando_apagar + dt : 0.0f;
    if (g_menu.segurando_apagar >= kSegurarApagar) {
        apagar_mundo(i);
        g_menu.segurando_apagar = 0.0f;
    }
    if (e.confirmar.apertou) confirmar_mundo();
}

// Setas e confirmar sobre o que a tela mostra.
void navegar(Tela tela, float dt) {
    const Entrada& e = g_entrada;
    const int n = linhas_da_tela(tela);
    if (n > 0) {
        const int passo = (e.baixo.repete ? 1 : 0) - (e.cima.repete ? 1 : 0);
        if (passo) mover_foco(tela, (foco_da_tela(tela) + passo + n) % n);
    }
    const int lado = (e.direita.repete ? 1 : 0) - (e.esquerda.repete ? 1 : 0);

    if (tela == Tela::Configuracoes && g_menu.aba == kAbaBotoes) {
        g_menu.vista_botoes = (g_menu.vista_botoes + lado + kVistasDeBotoes) % kVistasDeBotoes;
    } else if (tela == Tela::Configuracoes) {
        usar_ajustes(tela, lado);
    } else if (tela == Tela::Mundos) {
        usar_mundos(lado, dt);
    } else if (e.confirmar.apertou) {
        const std::vector<ItemMenu> itens = itens_da_tela(tela);
        const int foco = foco_da_tela(tela);
        if (foco < (int)itens.size()) executar(itens[foco].acao);
    }
}

}  // namespace
}  // namespace ui

bool save_checkpoint() {
    if (!save_game_in_background(world_slot_path(ui::g_menu.mundo_atual).c_str())) return false;
    ui::g_menu.salvo_em = g_day_time;
    return true;
}

void refresh_saved_worlds() { ui::g_menu.mundos = ui::ler_mundos(); }

bool menu_covers_screen() { return g_state != GameState::Playing || g_show_build_menu || g_minimap.world_map_open; }

void menu_preview_worlds(bool novo) { ui::abrir_mundos(novo); }

void menu_preview_loading(float progresso) { ui::g_menu.carregamento = progresso; }

void menu_preview_exit_confirm() {
    ui::g_menu.foco_pausa = 4;
    ui::g_menu.tela_anterior = ui::Tela::Pausa;
    ui::g_menu.marca = 4;
    ui::g_menu.idade = 1.0f;
    ui::g_menu.confirmar = (int)ui::Acao::MenuPrincipal;
}

void menu_preview_settings(int aba, int foco) {
    ui::g_menu.aba = aba;
    ui::g_menu.foco_config[aba] = foco;
}

void menu_pad_news() {
    using namespace ui;
    bool lost = false;
    while (take_lost_pad() >= 0) lost = true;
    const int news = take_pad_news();
    if (news == 0) return;
    if (lost && g_state == GameState::Playing) {
        g_state = GameState::Paused;
        g_menu.sem_controle = true;
        g_menu.controle_voltou = false;
        g_menu.foco_unico = 0;
    } else if (g_menu.sem_controle && g_state != GameState::Playing) {
        g_menu.controle_voltou = news > 0;
        if (news > 0) act_take_pad();       // a tela ja' mostra o botao que continua
    } else {
        const char* texto = news > 0 ? "Controle conectado" : "Controle desconectado";
        if (g_state == GameState::Playing) ui::avisar(texto, TipoAviso::Controle);
        else avisar(texto);
    }
}

bool update_menu_input(float dt) {
    using namespace ui;
    ler_toques(dt);
    g_menu.aviso_tempo = std::max(0.0f, g_menu.aviso_tempo - dt);

    if (g_state == GameState::Playing) {
        recomecar_menu();
        return false;
    }

    // Os saves so' sao relidos ao entrar no titulo, na pausa e na lista de mundos.
    if (g_menu.mundos.empty()) g_menu.mundos = ler_mundos();

    const Tela tela = tela_atual();
    acompanhar_tela(tela, dt);

    if (tela == Tela::Carregamento || (tela == Tela::Morte && g_menu.idade < kEsperaMorte)) {
        g_mouse_left_clicked = false;
        return true;
    }
    if (usar_atalhos(tela)) return true;
    navegar(tela, dt);

    if (g_state != GameState::Playing) usar_mouse(tela_atual());
    return true;
}
