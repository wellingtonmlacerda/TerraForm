#pragma once

#include <string>
#include <vector>

// ============= Opcoes de linha de comando =============
// Sem nenhuma opcao o jogo abre exatamente como sempre. As opcoes existem para automacao: rodar com
// uma pasta de dados separada e gerar as capturas do modo de verificacao (verify_mode.h).
//
//   --data-dir <pasta>    usa esta pasta no lugar de %APPDATA%\TerraForm (criada se nao existir)
//   --seed <N>            semente do mundo ("Novo Jogo" tambem passa a usar esta)
//   --load <save>         abre este save, sem nunca gravar nele
//   --size <LxA>          tamanho da janela/captura (padrao 1280x720)
//   --verify <all|a,b>    gera as capturas das cenas e sai
//   --bench <all|a,b>     mede as cenas como em jogo: relogio real, camera em movimento, resolucao dinamica
//   --out <pasta>         onde gravar as imagens e o report.json, ou o bench.json
//   --scale <60..100>     resolucao da cena, em % da janela (padrao: 100 nas capturas, a do jogo no --bench)
//   --no-hud              capturas de mundo sem a interface por cima
//   --list                lista as cenas e sai
//   --help                mostra este resumo e sai

struct AppOptions {
    std::string data_dir;
    std::string load_path;
    std::string out_dir;
    std::vector<std::string> scenes;   // vazio = todas
    unsigned seed = 0;
    bool has_seed = false;
    int width = 1280;
    int height = 720;
    int scale_percent = 0;             // 0 = nao pedida
    bool verify = false;
    bool bench = false;
    bool no_hud = false;
    bool list = false;
    bool help = false;
};

// False quando ha erro, com a explicacao em out_error. Opcao desconhecida e' ERRO e nao algo a
// ignorar: um "--verifi" digitado errado abriria o jogo de verdade, com janela e com os dados reais
// do jogador, no meio de uma rotina automatica.
bool parse_app_options(int argc, const char* const* argv, AppOptions& out, std::string& out_error);

// Texto do --help.
const char* app_options_usage();
