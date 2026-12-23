# Frontend do Pingo OS: pingo-retro (jogos) e pingo-launcher (listas)
CC ?= gcc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
override CFLAGS += -Wall -Wextra -Wno-unused-parameter -Iinclude -Icommon
SDL_CFLAGS = $(shell $(PKG_CONFIG) --cflags sdl2)
SDL_LIBS = $(shell $(PKG_CONFIG) --libs sdl2)
TTF_LIBS = $(shell $(PKG_CONFIG) --libs SDL2_ttf)
ALSA_LIBS = $(shell $(PKG_CONFIG) --libs alsa)
ZIP_CFLAGS = $(shell $(PKG_CONFIG) --cflags libzip)
ZIP_LIBS = $(shell $(PKG_CONFIG) --libs libzip)

COMMON_SRC = common/osd.c common/fbcopy.c common/ui.c common/textos.c common/luzes.c common/controle2.c
COMMON_HDR = common/controle2.h common/osd.h common/fbcopy.h common/ui.h common/luzes.h common/textos.h common/textos_pt.h
LAUNCHER_SRC = launcher/main.c launcher/library.c
LAUNCHER_HDR = launcher/library.h

all: pingo-retro pingo-launcher pingo-leds pingo-arcade

# RetroAchievements: o Buildroot passa RC_CFLAGS (-DPINGO_RA ...) e RC_LIBS;
# sem eles (build no PC), o ra.c vira funções vazias
RC_CFLAGS ?=
RC_LIBS ?=
ifneq ($(RC_CFLAGS),)
CURL_CFLAGS = $(shell $(PKG_CONFIG) --cflags libcurl)
CURL_LIBS = $(shell $(PKG_CONFIG) --libs libcurl)
endif

# Gravar vídeo: o Buildroot passa REC_CFLAGS (-DPINGO_REC) e REC_LIBS quando a
# imagem tem o ffmpeg (portáteis); sem eles o gravar.c vira funções vazias
REC_CFLAGS ?=
REC_LIBS ?=

pingo-retro: pingo-retro.c gravar.c gravar.h ra.c ra.h chd_hash.c chd_hash.h common/imagem.c common/imagem.h include/libretro.h include/stb_image.h include/stb_image_write.h $(COMMON_SRC) $(COMMON_HDR)
	$(CC) $(CFLAGS) $(SDL_CFLAGS) $(ZIP_CFLAGS) $(RC_CFLAGS) $(CURL_CFLAGS) $(REC_CFLAGS) $(LDFLAGS) \
		-o $@ pingo-retro.c gravar.c ra.c chd_hash.c common/imagem.c $(COMMON_SRC) $(RC_LIBS) $(CURL_LIBS) $(REC_LIBS) \
		$(TTF_LIBS) $(SDL_LIBS) $(ALSA_LIBS) $(ZIP_LIBS) -ldl -lm

pingo-launcher: $(LAUNCHER_SRC) $(LAUNCHER_HDR) $(COMMON_SRC) $(COMMON_HDR)
	$(CC) $(CFLAGS) $(SDL_CFLAGS) $(LDFLAGS) -o $@ $(LAUNCHER_SRC) $(COMMON_SRC) \
		$(TTF_LIBS) $(SDL_LIBS) $(ALSA_LIBS) -lm

# Galeria do Pingo Arcade (bartop): só SDL2, SDL2_ttf e o leitor de PNG
pingo-arcade: arcade/main.c common/imagem.c common/imagem.h common/controle2.c common/controle2.h common/fbcopy.c common/fbcopy.h include/stb_image.h include/stb_image_write.h
	$(CC) $(CFLAGS) $(SDL_CFLAGS) $(LDFLAGS) -o $@ arcade/main.c common/imagem.c common/controle2.c common/fbcopy.c \
		$(TTF_LIBS) $(SDL_LIBS) -lm

pingo-leds: pingo-leds.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ pingo-leds.c -lm

install: all
	install -D -m 0755 pingo-retro $(DESTDIR)/usr/bin/pingo-retro
	install -D -m 0755 pingo-launcher $(DESTDIR)/usr/bin/pingo-launcher
	install -D -m 0755 pingo-leds $(DESTDIR)/usr/bin/pingo-leds
	install -D -m 0755 pingo-arcade $(DESTDIR)/usr/bin/pingo-arcade
	install -D -m 0755 pingo-shell $(DESTDIR)/usr/bin/pingo-shell
	for f in idiomas/*.txt; do \
		install -D -m 0644 $$f $(DESTDIR)/usr/share/pingo/idiomas/$$(basename $$f) || exit 1; \
	done
	for f in cores/*.opts; do \
		install -D -m 0644 $$f $(DESTDIR)/usr/share/pingo/cores/$$(basename $$f) || exit 1; \
	done

clean:
	rm -f pingo-retro pingo-launcher pingo-leds pingo-arcade

.PHONY: all install clean
