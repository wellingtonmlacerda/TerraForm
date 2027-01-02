#include "app_options.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// Limites da janela: abaixo do minimo a interface nao cabe (ver SetWindowMinSize), e o teto e' o
// maior lado de textura que toda GPU com OpenGL 3.3 usada pelo jogo aceita com folga.
static constexpr int kMinWidth = 640;
static constexpr int kMinHeight = 360;
static constexpr int kMaxSide = 8192;

const char* app_options_usage() {
    return
        "Uso: TerraForma.exe [opcoes]\n"
        "  --data-dir <pasta>    pasta de dados do jogador (padrao: %APPDATA%\\TerraForm)\n"
        "  --seed <N>            semente do mundo\n"
        "  --load <save>         abre este save, sem nunca gravar nele\n"
        "  --size <LxA>          tamanho da janela (padrao 1280x720)\n"
        "  --verify <all|a,b>    gera as capturas das cenas e sai (exige --out)\n"
        "  --bench <all|a,b>     mede os quadros por segundo das cenas, como em jogo, e sai (exige --out)\n"
        "  --out <pasta>         onde gravar as capturas e o report.json, ou o bench.json\n"
        "  --scale <60..100>     resolucao da cena, em % da janela (capturas: 100; --bench: a do jogo)\n"
        "  --no-hud              capturas de mundo sem a interface por cima\n"
        "  --list                lista as cenas e sai\n"
        "  --help                mostra este resumo e sai\n";
}

static bool parse_unsigned(const char* text, unsigned& out) {
    if (!text || !*text || *text == '-') return false;
    errno = 0;
    char* end = nullptr;
    unsigned long v = std::strtoul(text, &end, 0);
    if (errno != 0 || end == text || *end != '\0') return false;
    out = (unsigned)v;
    return true;
}

static bool parse_size(const char* text, int& out_w, int& out_h) {
    int w = 0, h = 0;
    char extra = 0;
    if (std::sscanf(text, "%dx%d%c", &w, &h, &extra) != 2) return false;
    if (w < kMinWidth || h < kMinHeight || w > kMaxSide || h > kMaxSide) return false;
    out_w = w;
    out_h = h;
    return true;
}

static std::vector<std::string> split_commas(const std::string& text) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= text.size()) {
        size_t comma = text.find(',', start);
        if (comma == std::string::npos) comma = text.size();
        if (comma > start) parts.push_back(text.substr(start, comma - start));
        start = comma + 1;
    }
    return parts;
}

bool parse_app_options(int argc, const char* const* argv, AppOptions& out, std::string& out_error) {
    out = AppOptions{};
    out_error.clear();

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];

        if (arg == "--no-hud") { out.no_hud = true; continue; }
        if (arg == "--list")   { out.list = true; continue; }
        if (arg == "--help")   { out.help = true; continue; }

        const bool takes_value = arg == "--data-dir" || arg == "--seed" || arg == "--load" ||
                                 arg == "--size" || arg == "--scale" || arg == "--verify" ||
                                 arg == "--bench" || arg == "--out";
        if (!takes_value) {
            out_error = "opcao desconhecida: " + arg;
            return false;
        }
        // Um "--" logo depois quase sempre e' o valor esquecido, nao um valor que comeca assim.
        if (i + 1 >= argc || std::strncmp(argv[i + 1], "--", 2) == 0 || argv[i + 1][0] == '\0') {
            out_error = "falta o valor de " + arg;
            return false;
        }
        const std::string value = argv[++i];

        if (arg == "--data-dir") {
            out.data_dir = value;
        } else if (arg == "--load") {
            out.load_path = value;
        } else if (arg == "--out") {
            out.out_dir = value;
        } else if (arg == "--seed") {
            if (!parse_unsigned(value.c_str(), out.seed)) {
                out_error = "semente invalida: " + value;
                return false;
            }
            out.has_seed = true;
        } else if (arg == "--scale") {
            unsigned percent = 0;
            if (!parse_unsigned(value.c_str(), percent) || percent < 60 || percent > 100) {
                out_error = "escala invalida: " + value + " (use de 60 a 100)";
                return false;
            }
            out.scale_percent = (int)percent;
        } else if (arg == "--size") {
            if (!parse_size(value.c_str(), out.width, out.height)) {
                out_error = "tamanho invalido: " + value + " (use LxA, de 640x360 a 8192x8192)";
                return false;
            }
        } else {
            (arg == "--bench" ? out.bench : out.verify) = true;
            out.scenes = split_commas(value);
            if (out.scenes.empty()) {
                out_error = arg + " precisa de 'all' ou de nomes de cena";
                return false;
            }
            for (const std::string& name : out.scenes) {
                if (name == "all") { out.scenes.clear(); break; }
            }
        }
    }

    if (out.verify && out.bench) {
        out_error = "--verify e --bench nao combinam: um para o relogio, o outro mede com ele andando";
        return false;
    }
    if ((out.verify || out.bench) && out.out_dir.empty()) {
        out_error = std::string(out.bench ? "--bench" : "--verify") + " precisa de --out <pasta>";
        return false;
    }
    if (out.has_seed && !out.load_path.empty()) {
        out_error = "--seed e --load nao combinam: o save ja traz o proprio mundo";
        return false;
    }
    return true;
}
