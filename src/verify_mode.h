#pragma once

struct AppOptions;

// ============================================================================
// MODO DE VERIFICACAO (--verify)
// ============================================================================
// Abre o jogo numa janela oculta e sem som, monta cada cena de verify_scenes.cpp, grava
// "<cena>.png" em --out e mede o tempo por quadro ali. O report.json reune as medidas.
//
// Duas execucoes seguidas, com o mesmo executavel e as mesmas opcoes, geram imagens IDENTICAS byte a
// byte: o relogio anda em passos fixos (game_clock.h), as sementes sao fixas, teclado e mouse reais
// sao ignorados (input.h) e todo o estado do jogo volta ao inicial antes de cada cena
// (session_state.h). E' isso que permite comparar antes e depois de uma mudanca; se uma imagem mudar
// sozinha entre duas execucoes, algum estado escapou de um desses quatro.
//
// Sem --data-dir usa uma pasta propria dentro de --out: nunca le nem grava os dados do jogador.

// Com --bench nada e' fotografado: as mesmas cenas rodam com o relogio de verdade, a camera em movimento e a
// resolucao dinamica do jogo, e o bench.json diz quantos quadros por segundo sairam e onde o tempo foi.

// Codigo de saida do processo: 0 = todas as cenas sairam, 1 = alguma falhou, 2 = cena inexistente.
int run_verify_mode(const AppOptions& options);

// --list
void list_verify_scenes();
