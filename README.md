# Mario Kart 8 Deluxe no PS4 (em desenvolvimento)

Adaptação do [Super-Mario-Odyssey-PS4](https://github.com/iHaiDeeZ/Super-Mario-Odyssey-PS4), de ShiroKlein, para o
**Mario Kart 8 Deluxe** (`0100152000022000`, versão **4.0.1**). O código ARM64 do jogo é traduzido para C no PC e
compilado para o PS4; os gráficos NVN passam para Vulkan (Mesa RADV).

**Porte para Mario Kart 8 Deluxe:** [Thiago](https://github.com/thiagobertoldo14-ux). **Projeto original e kit NX2Jaguar:** ShiroKlein.

> **Situação.** Roda em um PS4 comum (não Pro) com GoldHEN. Na primeira sessão registrada foram quase 30 minutos e 8
> pistas sem travar, em 1080p. Não há aqui código, dados, shaders ou chaves do jogo, nem pacote pronto: cada um usa a
> própria cópia e monta o seu.

## Desempenho medido no PS4 (versão 00.02, 1080p)

| | Valor |
|---|---|
| FPS médio / mediana | 54 / 57 |
| Segundos com menos de 50 FPS | 17% |
| Segundos com menos de 30 FPS | 3% (quase todos ao carregar) |
| Lógica do jogo, por quadro, em corrida | cerca de 16 ms (é o limite atual) |
| Placa de vídeo, por quadro, em corrida | cerca de 7 ms |

| Funciona | Ainda não |
|---|---|
| Título, menus, personagens, karts, taças e corridas | Paradas de até 6 segundos ao carregar uma pista |
| Vídeos de prévia dos menus | Engasgos na primeira vez que um efeito aparece |
| Menu rápido (L3 + R3) e contador de FPS | Rostos dos Miis: as peças são do firmware da Nintendo e não estão aqui |
| Som e controle do PS4 | Online e rede local: respondem "desligado" |
| | Batalha, multijogador e as demais pistas: não testados |

## O que mudou em relação ao projeto original

| Parte | Mudança |
|---|---|
| `runtime/` | Conta, `mii:e`, dados de sistema dos Miis, `ldn:u`, amigos e SSL; vídeos com o outro construtor de `movie::Decoder` e VP8 |
| `engines/nintendoware/` | Lê os formatos mais antigos deste jogo (BFRES 4 e 5, BFSHA 3, VFXB 0x15, `.sharcb` de quatro listas) |
| `tests/` | Testes desses formatos e do novo construtor |
| `games/mario-kart-8-deluxe/` | Novo: perfil do jogo, com a correção do travamento dos Miis em `[lift.words.main]` |
| `nx2jaguar/`, `ps4/`, `docs/` | Só textos e comentários |
| `games/mario-odyssey/` | Retirado: endereços e rotinas que só valem para o Odyssey |

## Como montar

1. Tenha a **sua** cópia do jogo já extraída, com a atualização 4.0.1 aplicada: `exefs`, `romfs` e `control`. O projeto não
   faz isso nem fornece chaves.
2. Prepare as ferramentas de [docs/BUILDING.md](docs/BUILDING.md) (WSL, ps4-kit, OpenOrbis, .NET).
3. Copie `game.local.toml.example` para `game.local.toml` e ponha os seus caminhos.
4. Rode, dentro de `games/mario-kart-8-deluxe`:

```sh
bash ../../nx2j doctor
bash ../../nx2j lift
bash ../../nx2j images
bash ../../nx2j host --gfx             # para experimentar no Linux
bash ../../nx2j library ps4
bash ../../nx2j shaders translator
bash ../../nx2j shaders engine index
bash ../../nx2j shaders engine records
bash ../../nx2j shaders misses
bash ../../nx2j shaders pack
bash ../../nx2j package
```

O padrão é um pacote único de cerca de 12,7 GB. Acima de 4 GB, o empacotador precisa do `scripts/build-pkgtool.sh` do ps4-kit.
Com `data = "beside"` no `game.toml`, o pacote fica com cerca de 356 MB e os arquivos do jogo vão uma vez para
`/data/MKDX15200/game`.

## Comandos

No WSL, dentro de `games/mario-kart-8-deluxe`:

```sh
source ~/nx2j-env.sh
bash ../../nx2j doctor
```

O guia completo, em inglês, está em [docs/BUILDING.md](docs/BUILDING.md), e todas as chaves do `game.toml` em
[docs/PROFILE.md](docs/PROFILE.md).

## Licença e créditos

Licença MIT, mantida do original: veja [LICENSE](LICENSE), [CREDITS.md](CREDITS.md) e
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Projeto de fã, sem ligação com a Nintendo ou a Sony. Use somente a sua
própria cópia do jogo e não compartilhe a pasta `build/` nem o pacote: eles contêm partes do jogo.
