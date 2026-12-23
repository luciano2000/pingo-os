/* SPDX-License-Identifier: GPL-2.0-only */
/* Gravar vídeo: o jogo em MP4 (H.264 pelo x264 + AAC), numa thread própria.
 * O laço do jogo só copia o quadro e o som para filas; se a codificação
 * atrasar, quadros do vídeo são descartados e o jogo nunca espera. Sem
 * PINGO_REC (build no PC, arcade), tudo vira nada. */
#ifndef PINGO_GRAVAR_H
#define PINGO_GRAVAR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum rec_pix { REC_RGB565, REC_XRGB8888, REC_RGB1555 };

/* Começa a gravar em path. w/h: o quadro como o core entrega (antes de
 * girar); rotation em passos de 90° anti-horários; aspect: proporção da tela
 * (já girada), 0 = a dos pixels. Devolve false se não deu para abrir. */
bool rec_start(const char *path, int w, int h, enum rec_pix fmt, int rotation, float aspect,
	       double fps, double sample_rate);
/* Um quadro do core (data NULL: quadro repetido, só o tempo anda) */
void rec_video(const void *data, int w, int h, size_t pitch);
/* Som do core: estéreo intercalado, na taxa do core */
void rec_audio(const int16_t *data, size_t frames);
/* Termina o arquivo (espera a thread) */
void rec_stop(void);
bool rec_active(void);
/* A thread parou sozinha (cartão cheio, erro de escrita) */
bool rec_failed(void);
bool rec_supported(void);

#endif
