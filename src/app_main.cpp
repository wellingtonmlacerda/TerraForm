// Ponto de entrada do TerraForma.exe: decide O QUE rodar. O jogo em si mora na biblioteca
// terraforma_core, compartilhada com o executavel de testes.

#include "app_options.h"
#include "user_paths.h"
#include "verify_mode.h"
#include "win32_platform.h"

#include <cstdio>
#include <string>

// Codigo de saida para uso errado, separado do 1 que o modo de verificacao devolve quando uma cena
// falha.
static constexpr int kExitBadUsage = 2;

int main(int argc, char** argv) {
    AppOptions options;
    std::string error;
    bool ok = parse_app_options(argc, argv, options, error);

    if (ok && !options.data_dir.empty() && !set_user_data_dir(options.data_dir)) {
        error = "nao foi possivel usar a pasta de dados: " + options.data_dir;
        ok = false;
    }
    if (!ok) {
        attach_parent_console();
        std::fprintf(stderr, "TERRAFORMA: %s\n\n%s", error.c_str(), app_options_usage());
        return kExitBadUsage;
    }

    if (options.help) {
        attach_parent_console();
        std::fputs(app_options_usage(), stdout);
        return 0;
    }
    if (options.list) {
        attach_parent_console();
        list_verify_scenes();
        return 0;
    }
    if (options.verify || options.bench) {
        attach_parent_console();
        silence_crash_dialogs();
        return run_verify_mode(options);
    }
    return run_game(options);
}
