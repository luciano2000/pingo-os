# Pingo OS: guia rápido para o Claude

Sistema para portáteis Anbernic H700 (RG35XX H e RG40XX H) e, no mesmo repositório, o
**Pingo Arcade** (Raspberry Pi 3 B+ num bartop, só FBNeo). Marca: "Pingo OS by
Retrogamer Brasil". Repo público: github.com/luciano2000/pingo-os (GPL-2.0).

## Como trabalhar

- Responder **sempre em português do Brasil**: conversa, docs e mensagens de commit.
- Nada em inglês na interface, exceto dip switches. Textos em `frontend/common/textos_pt.h`
  com a tradução em `frontend/idiomas/en.txt`; toda string nova vai nos dois.
- O aparelho é fraco: nada de trabalho periódico no laço do jogo sem necessidade (abrir
  `/dev/input/event*` custa 13–25 ms no kernel do H700 e já causou engasgo).
- Commit e push direto na `main`.
- **Confirmar antes** de criar tag, publicar release ou qualquer coisa pública.
- Nunca pôr credenciais de Wi-Fi no repositório nem na imagem.
- Antes de investigar bug de hardware do H700, olhar primeiro o ROCKNIX (código e PRs).

## Onde está cada coisa

- `docs/especificacao.md`: especificação geral. `docs/fase0.md`, `fase1.md`, `fase2.md`:
  o que foi feito em cada fase, com checklists. `docs/arcade.md`: plano e estado do arcade
  (inclui o backlog do arcade). `docs/releases/vX.Y.Z-beta.md`: notas de cada versão.
- `frontend/launcher/`: interface (listas, menus, Wi-Fi…). `frontend/pingo-retro.c`:
  frontend libretro (menu do jogo, botões, saves, capturas, RetroAchievements em `ra.c`).
  `frontend/arcade/`: galeria do arcade. `frontend/common/`: código compartilhado
  (`controle2.c`, `imagem.c`, `textos.c`, `ui.c`…).
- `scripts/build.sh`: build em Docker (Buildroot). `scripts/gravar-sistema.sh`: grava a
  imagem no cartão sem apagar a partição ROMS.

## Compilar

- Só o frontend: `scripts/build.sh <rg35xxh|arcade> pingo-frontend-rebuild`.
- Imagem completa: `scripts/build.sh rg35xxh pingo-frontend-rebuild all` gera
  `output/rg35xxh/images/pingo-os-rg35xxh.img` e `pingo-os-rg40xxh.img` (+ `.img.xz`).
- O `VERSION_ID` vem do `git describe`: criar a tag **antes** do build da release.

## Testar no aparelho

- Portáteis: SSH só pelo USB, `root@192.168.7.2`, senha `pingo` (pública). Sem chave SSH;
  usar `SSH_ASKPASS` com um script no scratchpad que imprime a senha.
- Arcade: SSH só por chave (`-i .cache/ssh/pingo-arcade`), pelo Wi-Fi. O IP muda: achar
  pelo MAC `b8:27:eb:ba:57:b7` (ping na 192.168.68.0/24 e depois `ip neigh`).
- Teste ao vivo sem regravar: copiar o binário para `/run/pt/<nome-novo>` e
  `mount --bind` sobre `/usr/bin/pingo-retro` (ou o launcher). Se der "Text file busy",
  usar outro nome. Antes de trocar: `while umount /usr/bin/pingo-retro; do :; done`.
- Os binários do aparelho são "stripped": conferir a versão com `strings`, não com `cmp`.
- Medir desempenho: parar o `S90pingo-ui` e rodar `timeout -s TERM 33 pingo-retro <core>
  <rom> <CONSOLE>`; ele imprime as linhas "fps, som na fila". Tem que dar 60,0.

## Gravar o cartão (o usuário roda)

1. Antes, confirmar qual `/dev` é o cartão certo com `lsblk`. O SD1 tem 14,8 GB com
   PINGOBOOT/ROMS. A linha `fdt` do extlinux na PINGOBOOT diz se é do 35XX ou do 40XX.
   O `/dev/sda` já foi outro disco.
2. Desmontar as partições com `udisksctl unmount`.
3. Passar o comando com **caminhos absolutos**:
   `sudo /home/lucianorocha/Projetos/pingo/scripts/gravar-sistema.sh /home/lucianorocha/Projetos/pingo/output/rg35xxh/images/pingo-os-<rg35xxh|rg40xxh>.img /dev/sdX`
4. Nunca digitar offsets de partição à mão.

Wi-Fi, conta do RA, saves, ports e capturas ficam na ROMS e sobrevivem à regravação.

## Release

1. Escrever `docs/releases/vX.Y.Z-beta.md`.
2. Criar a tag anotada `vX.Y.Z-beta` e fazer o build completo.
3. Gerar os `.sha256` dos `.img.xz`.
4. `gh release create --prerelease` com os dois `.img.xz` e os `.sha256`.

## Estado (2026-12-23)

- Última versão: **v0.3.8-beta** (Gravar vídeo; luzes brancas a 50 %). No 40XX está a build de teste da mesma coisa; o 35XX ainda está com a v0.3.7.
- Recursos dessa versão:
  - botões com os nomes de cada console (o FBNeo usa os nomes de cada jogo);
  - chaves de dificuldade do Atari na tela Botões;
  - nome completo dos jogos de arcade;
  - controle 2 só quando há um plugado;
  - bateria lida a cada 60 s.
- A v0.3.6 trouxe "Capturar tela" (PNG em `ROMS/Screenshots`).
- Os portáteis **não** vão ter vídeos (só o arcade), nem Bluetooth, nem sincronização de saves
  (cada aparelho tem os seus; copiar à mão).
- Ideia aceita: fone USB-C com DAC (driver já no kernel), esperando o usuário ter um adaptador.
- Depois da v0.3.8 (ainda não publicado): o boot esvazia a lixeira que o Linux/Mac deixam na ROMS e no SD2 (`.Trash-*`, `.Trashes`, `$RECYCLE.BIN`, em `pingo-storage`).
- Desde a v0.3.8: **Gravar vídeo** no menu do jogo (`frontend/gravar.c`, ffmpeg mínimo + x264,
  só nos portáteis; `docs/fase2.md`). Luzes do 40XX começam brancas a 50 %. README com "Features".
- Pendente:
  - **Arcade:** confirmar na Pi a correção do glitch ao sair do jogo ("Carregando…"
    agora vai para a tela) e marcar em `docs/arcade.md`. O resto do backlog do arcade
    está em `docs/arcade.md`.
  - **Portáteis:** testar "Carregar" bloqueado no hardcore do RA; conferir as opções de
    core por console. Ficar de olho no despertar fantasma durante a suspensão.
