// SPDX-License-Identifier: GPL-2.0-only
/* Gravar vídeo do jogo em MP4: H.264 (libx264, ultrafast) + AAC, com o
 * libavcodec/libavformat do ffmpeg mínimo da imagem.
 *
 * - O laço do jogo copia cada quadro do core para uma fila de 6 e o som
 *   para um anel de 2 s. Fila cheia = o quadro é descartado (o vídeo pula
 *   um quadro, o jogo não espera nunca).
 * - Uma thread nos núcleos 1 a 3 converte e codifica (o x264 ultrafast com 3
 *   threads, em fatias, sem atrasar quadros). Medido no RG40XX H, 30 s por
 *   console: jogos em 60,0 fps gravando; x264 ~8 ms por quadro em 640x448
 *   (Mega Drive 2x), quase nenhum quadro do vídeo perdido. O PlayStation em
 *   640x480 perde alguns nas cenas mais pesadas (abertura da Sony).
 * - O tempo vem do jogo, não do relógio: quadro n = n / fps do core e o som
 *   pela contagem de amostras. Menu aberto e suspensão não geram nada, então
 *   a gravação simplesmente pausa.
 * - Imagem na resolução do jogo, girada como na tela; jogos pequenos (até
 *   400x300) vão em 2x, pixel duplicado, para não borrar quando o vídeo for
 *   ampliado no celular/PC. A proporção da tela vai como SAR no MP4.
 * - Cartão com menos de 32 MB livres: para sozinho e fecha o arquivo direito.
 */
#define _GNU_SOURCE
#include "gravar.h"

#ifndef PINGO_REC

bool rec_start(const char *path, int w, int h, enum rec_pix fmt, int rotation, float aspect,
	       double fps, double sample_rate)
{
	return false;
}
void rec_video(const void *data, int w, int h, size_t pitch) {}
void rec_audio(const int16_t *data, size_t frames) {}
void rec_stop(void) {}
bool rec_active(void) { return false; }
bool rec_failed(void) { return false; }
bool rec_supported(void) { return false; }

#else

#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>

#define NSLOT      12
#define AUDIO_OUT  48000
#define MIN_FREE   (32ull << 20)

struct slot {
	uint8_t *buf;
	size_t cap, pitch;
	int w, h;
	int64_t pts;
};

static struct {
	bool active, failed;
	/* parâmetros */
	enum rec_pix fmt;
	int rot, bw, bh, s, ow, oh; /* base girada, escala, saída (par) */
	double fps, t_yuv, t_x264; /* tempos somados, para o log */
	unsigned n_enc;
	char dir[4096];
	/* filas */
	pthread_t th;
	pthread_mutex_t mu;
	pthread_cond_t cv;
	bool stop;
	struct slot slots[NSLOT];
	int head, count; /* head = próximo a codificar */
	int64_t vpts;
	unsigned drops;
	int16_t *aring;
	size_t acap, ahead, acount; /* em quadros estéreo */
	/* ffmpeg */
	AVFormatContext *oc;
	AVCodecContext *venc, *aenc;
	AVStream *vst, *ast;
	AVFrame *vframe, *aframe;
	AVPacket *pkt;
	SwrContext *swr;
	AVAudioFifo *fifo;
	int64_t apts;
	uint8_t *planes; /* duas linhas em R, G, B: 6 x (bw + 1) */
	int *xmap, *ymap, mw, mh; /* vizinho para o tamanho base, feito para mw x mh */
	float *aconv[2];
	int aconv_cap;
} R;

bool rec_supported(void) { return true; }
bool rec_active(void) { return R.active; }
bool rec_failed(void) { return R.failed; }

/* ---- conversão ------------------------------------------------------- */

/* Tabelas de vizinho para o tamanho base (bw x bh): usadas ao girar
 * (arcade vertical) ou quando o core troca de resolução no meio
 * (PlayStation); o caso comum lê a linha direto. */
static void maps_for(int w, int h)
{
	if (w == R.mw && h == R.mh)
		return;
	int rw = R.rot & 1 ? h : w, rh = R.rot & 1 ? w : h; /* tamanho girado */
	for (int x = 0; x < R.bw; x++)
		R.xmap[x] = x * rw / R.bw;
	for (int y = 0; y < R.bh; y++)
		R.ymap[y] = y * rh / R.bh;
	R.mw = w;
	R.mh = h;
}

/* Os laços abaixo são simples de propósito: com -O3 o GCC os vetoriza (NEON,
 * 8 pixels por instrução, contas em 16 bits). Medido no RG40XX H: 640x480
 * caiu de ~6,5 ms para ~1,5 ms por quadro. */
#pragma GCC push_options
#pragma GCC optimize("O3")

/* Uma linha em três planos R, G, B de 8 bits */
static void src_row(const struct slot *sl, int y, uint8_t *restrict pr, uint8_t *restrict pg,
		    uint8_t *restrict pb)
{
	const int bw = R.bw, w = sl->w, h = sl->h, uy = R.ymap[y];
	const int *xm = R.xmap;
	if (R.rot == 0 && w == bw) { /* o caso comum: a linha direto */
		const uint8_t *row = sl->buf + (size_t)uy * sl->pitch;
		if (R.fmt == REC_XRGB8888) {
			const uint32_t *restrict p = (const uint32_t *)row;
			for (int x = 0; x < bw; x++) {
				pr[x] = (uint8_t)(p[x] >> 16);
				pg[x] = (uint8_t)(p[x] >> 8);
				pb[x] = (uint8_t)p[x];
			}
		} else if (R.fmt == REC_RGB565) {
			const uint16_t *restrict p = (const uint16_t *)row;
			for (int x = 0; x < bw; x++) {
				uint16_t c = p[x];
				pr[x] = (uint8_t)((c >> 8 & 0xF8) | c >> 13);
				pg[x] = (uint8_t)((c >> 3 & 0xFC) | (c >> 9 & 3));
				pb[x] = (uint8_t)((c << 3 & 0xF8) | (c >> 2 & 7));
			}
		} else {
			const uint16_t *restrict p = (const uint16_t *)row;
			for (int x = 0; x < bw; x++) {
				uint16_t c = p[x];
				pr[x] = (uint8_t)((c >> 7 & 0xF8) | (c >> 12 & 7));
				pg[x] = (uint8_t)((c >> 2 & 0xF8) | (c >> 7 & 7));
				pb[x] = (uint8_t)((c << 3 & 0xF8) | (c >> 2 & 7));
			}
		}
		return;
	}
	for (int x = 0; x < bw; x++) { /* girado e/ou outra resolução: pixel a pixel */
		int ux = xm[x], sx, sy;
		switch (R.rot) { /* anti-horário, como na captura de tela */
		case 1:  sx = w - 1 - uy; sy = ux;         break;
		case 2:  sx = w - 1 - ux; sy = h - 1 - uy; break;
		case 3:  sx = uy;         sy = h - 1 - ux; break;
		default: sx = ux;         sy = uy;         break;
		}
		const uint8_t *row = sl->buf + (size_t)sy * sl->pitch;
		unsigned c, r, g, b;
		switch (R.fmt) {
		case REC_XRGB8888:
			c = ((const uint32_t *)row)[sx];
			r = c >> 16 & 255; g = c >> 8 & 255; b = c & 255;
			break;
		case REC_RGB565:
			c = ((const uint16_t *)row)[sx];
			r = c >> 11 & 31; g = c >> 5 & 63; b = c & 31;
			r = r << 3 | r >> 2; g = g << 2 | g >> 4; b = b << 3 | b >> 2;
			break;
		default:
			c = ((const uint16_t *)row)[sx];
			r = c >> 10 & 31; g = c >> 5 & 31; b = c & 31;
			r = r << 3 | r >> 2; g = g << 3 | g >> 2; b = b << 3 | b >> 2;
		}
		pr[x] = (uint8_t)r;
		pg[x] = (uint8_t)g;
		pb[x] = (uint8_t)b;
	}
}

/* BT.601, faixa limitada, tudo em 16 bits sem sinal (o +32768 desloca o
 * negativo: o maior valor fica em 61456) */
static inline uint8_t yof(uint16_t r, uint16_t g, uint16_t b)
{
	return (uint8_t)(((uint16_t)(66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
}
static inline uint8_t uof(uint16_t r, uint16_t g, uint16_t b)
{
	return (uint8_t)((uint16_t)(32896 + 112 * b - 38 * r - 74 * g) >> 8);
}
static inline uint8_t vof(uint16_t r, uint16_t g, uint16_t b)
{
	return (uint8_t)((uint16_t)(32896 + 112 * r - 94 * g - 18 * b) >> 8);
}

static void row_y(const uint8_t *restrict r, const uint8_t *restrict g, const uint8_t *restrict b,
		  uint8_t *restrict y, int n)
{
	for (int x = 0; x < n; x++)
		y[x] = yof(r[x], g[x], b[x]);
}

/* 2x: cada pixel do jogo = 2x2 de luma e 1 de croma */
static void row_2x(const uint8_t *restrict r, const uint8_t *restrict g, const uint8_t *restrict b,
		   uint8_t *restrict y0, uint8_t *restrict y1, uint8_t *restrict u,
		   uint8_t *restrict v, int n)
{
	for (int x = 0; x < n; x++) {
		uint8_t l = yof(r[x], g[x], b[x]);
		y0[2 * x] = y0[2 * x + 1] = l;
		u[x] = uof(r[x], g[x], b[x]);
		v[x] = vof(r[x], g[x], b[x]);
	}
	memcpy(y1, y0, (size_t)2 * n);
}

/* 1x: croma da média de 2x2 (duas linhas a, b; n pares) */
static void row_uv(const uint8_t *restrict ra, const uint8_t *restrict ga,
		   const uint8_t *restrict ba, const uint8_t *restrict rb,
		   const uint8_t *restrict gb, const uint8_t *restrict bb, uint8_t *restrict u,
		   uint8_t *restrict v, int n)
{
	for (int x = 0; x < n; x++) {
		uint16_t r = (uint16_t)(ra[2 * x] + ra[2 * x + 1] + rb[2 * x] + rb[2 * x + 1] + 2) >> 2;
		uint16_t g = (uint16_t)(ga[2 * x] + ga[2 * x + 1] + gb[2 * x] + gb[2 * x + 1] + 2) >> 2;
		uint16_t b = (uint16_t)(ba[2 * x] + ba[2 * x + 1] + bb[2 * x] + bb[2 * x + 1] + 2) >> 2;
		u[x] = uof(r, g, b);
		v[x] = vof(r, g, b);
	}
}

/* Quadro -> YUV 4:2:0 no tamanho de saída */
static void to_yuv(const struct slot *sl, AVFrame *f)
{
	uint8_t *Y = f->data[0], *U = f->data[1], *V = f->data[2];
	const int ly = f->linesize[0], lu = f->linesize[1], lv = f->linesize[2], bw = R.bw;
	const int st = bw + 1; /* +1: a coluna ímpar do fim se repete */
	uint8_t *pr = R.planes, *pg = pr + 2 * st, *pb = pg + 2 * st;
	maps_for(sl->w, sl->h);
	if (R.s == 2) {
		for (int y = 0; y < R.bh; y++) {
			src_row(sl, y, pr, pg, pb);
			uint8_t *y0 = Y + (size_t)(2 * y) * ly;
			row_2x(pr, pg, pb, y0, y0 + ly, U + (size_t)y * lu, V + (size_t)y * lv, bw);
		}
		return;
	}
	for (int y = 0; y < R.oh / 2; y++) {
		int ya = 2 * y, yb = 2 * y + 1 < R.bh ? 2 * y + 1 : R.bh - 1;
		src_row(sl, ya, pr, pg, pb);
		src_row(sl, yb, pr + st, pg + st, pb + st);
		if (bw & 1)
			for (int k = 0; k < 2; k++) {
				pr[k * st + bw] = pr[k * st + bw - 1];
				pg[k * st + bw] = pg[k * st + bw - 1];
				pb[k * st + bw] = pb[k * st + bw - 1];
			}
		uint8_t *y0 = Y + (size_t)ya * ly;
		row_y(pr, pg, pb, y0, R.ow);
		row_y(pr + st, pg + st, pb + st, y0 + ly, R.ow);
		row_uv(pr, pg, pb, pr + st, pg + st, pb + st, U + (size_t)y * lu, V + (size_t)y * lv,
		       R.ow / 2);
	}
}

#pragma GCC pop_options

/* ---- codificação ----------------------------------------------------- */

static bool err(const char *what, int r)
{
	char b[AV_ERROR_MAX_STRING_SIZE];
	av_strerror(r, b, sizeof(b));
	fprintf(stderr, "gravar: %s: %s\n", what, b);
	return false;
}

static bool drain(AVCodecContext *c, AVStream *st)
{
	for (;;) {
		int r = avcodec_receive_packet(c, R.pkt);
		if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
			return true;
		if (r < 0)
			return err("receive_packet", r);
		av_packet_rescale_ts(R.pkt, c->time_base, st->time_base);
		R.pkt->stream_index = st->index;
		if ((r = av_interleaved_write_frame(R.oc, R.pkt)) < 0)
			return err("write_frame", r);
	}
}

static bool encode_video(const struct slot *sl)
{
	if (av_frame_make_writable(R.vframe) < 0)
		return false;
	struct timespec t1, t2;
	clock_gettime(CLOCK_MONOTONIC, &t1);
	to_yuv(sl, R.vframe);
	clock_gettime(CLOCK_MONOTONIC, &t2);
	R.t_yuv += (t2.tv_sec - t1.tv_sec) * 1e3 + (t2.tv_nsec - t1.tv_nsec) / 1e6;
	R.n_enc++;
	R.vframe->pts = (int64_t)(sl->pts * 90000.0 / R.fps + 0.5);
	int r = avcodec_send_frame(R.venc, R.vframe);
	bool ok = r < 0 ? err("send_frame vídeo", r) : drain(R.venc, R.vst);
	struct timespec t3;
	clock_gettime(CLOCK_MONOTONIC, &t3);
	R.t_x264 += (t3.tv_sec - t2.tv_sec) * 1e3 + (t3.tv_nsec - t2.tv_nsec) / 1e6;
	return ok;
}

/* Som do anel -> resample para 48 kHz float -> AAC de 1024 em 1024 */
static bool encode_audio(const int16_t *in, int frames, bool flush)
{
	if (!R.aenc)
		return true;
	if (frames > 0 || flush) {
		int out_max = swr_get_out_samples(R.swr, frames);
		if (out_max > R.aconv_cap) {
			for (int c = 0; c < 2; c++) {
				free(R.aconv[c]);
				R.aconv[c] = malloc(sizeof(float) * (size_t)out_max);
			}
			R.aconv_cap = out_max;
		}
		if (!R.aconv[0] || !R.aconv[1])
			return false;
		const uint8_t *src[1] = { (const uint8_t *)in };
		int n = swr_convert(R.swr, (uint8_t **)R.aconv, out_max, frames ? src : NULL, frames);
		if (n > 0)
			av_audio_fifo_write(R.fifo, (void **)R.aconv, n);
	}
	int fs = R.aenc->frame_size;
	while (av_audio_fifo_size(R.fifo) >= fs || (flush && av_audio_fifo_size(R.fifo) > 0)) {
		int n = av_audio_fifo_size(R.fifo) < fs ? av_audio_fifo_size(R.fifo) : fs;
		if (av_frame_make_writable(R.aframe) < 0)
			return false;
		R.aframe->nb_samples = n;
		av_audio_fifo_read(R.fifo, (void **)R.aframe->data, n);
		R.aframe->pts = R.apts;
		R.apts += n;
		int r = avcodec_send_frame(R.aenc, R.aframe);
		if (r < 0)
			return err("send_frame som", r);
		if (!drain(R.aenc, R.ast))
			return false;
	}
	return true;
}

static bool low_space(void)
{
	struct statvfs sv;
	return statvfs(R.dir, &sv) == 0 && (unsigned long long)sv.f_bavail * sv.f_frsize < MIN_FREE;
}

static void *rec_thread(void *arg)
{
	cpu_set_t set; /* núcleos 1 a 3 (as threads do x264 já nasceram neles) */
	CPU_ZERO(&set);
	for (int c = 1; c < 4; c++)
		CPU_SET(c, &set);
	pthread_setaffinity_np(pthread_self(), sizeof(set), &set);

	int16_t *abuf = malloc(R.acap * 4);
	bool ok = abuf != NULL;
	time_t last_check = 0;
	for (;;) {
		pthread_mutex_lock(&R.mu);
		while (!R.stop && !R.count && R.acount < 1024)
			pthread_cond_wait(&R.cv, &R.mu);
		bool stop = R.stop;
		size_t an = R.acount; /* tira o som do anel */
		for (size_t i = 0; abuf && i < an; i++)
			memcpy(abuf + i * 2, R.aring + ((R.ahead + i) % R.acap) * 2, 4);
		R.ahead = (R.ahead + an) % R.acap;
		R.acount = 0;
		int vn = R.count;
		pthread_mutex_unlock(&R.mu);

		if (ok)
			ok = encode_audio(abuf, (int)an, false);
		for (int i = 0; i < vn && ok; i++) {
			ok = encode_video(&R.slots[R.head]); /* head só muda aqui */
			pthread_mutex_lock(&R.mu); /* libera o lugar na fila */
			R.head = (R.head + 1) % NSLOT;
			R.count--;
			pthread_mutex_unlock(&R.mu);
		}
		if (!ok)
			break;
		time_t now = time(NULL);
		if (now - last_check >= 5) {
			last_check = now;
			if (low_space()) {
				fprintf(stderr, "gravar: cartão quase cheio, parando\n");
				R.failed = true;
				break;
			}
		}
		if (stop)
			break;
	}
	if (!ok) {
		fprintf(stderr, "gravar: erro ao codificar/gravar\n");
		R.failed = true;
	} else {
		/* fim: o resto do som, depois esvazia os dois codificadores */
		encode_audio(NULL, 0, true);
		avcodec_send_frame(R.venc, NULL);
		drain(R.venc, R.vst);
		avcodec_send_frame(R.aenc, NULL);
		drain(R.aenc, R.ast);
	}
	if (av_write_trailer(R.oc) < 0)
		R.failed = true;
	free(abuf);
	/* não aceita mais quadros (rec_stop ainda não foi chamado se parou sozinho) */
	pthread_mutex_lock(&R.mu);
	R.stop = true;
	pthread_mutex_unlock(&R.mu);
	return NULL;
}

/* ---- abrir/fechar ---------------------------------------------------- */

static void cleanup(void)
{
	if (R.oc && R.oc->pb)
		avio_closep(&R.oc->pb);
	avformat_free_context(R.oc);
	avcodec_free_context(&R.venc);
	avcodec_free_context(&R.aenc);
	av_frame_free(&R.vframe);
	av_frame_free(&R.aframe);
	av_packet_free(&R.pkt);
	swr_free(&R.swr);
	if (R.fifo)
		av_audio_fifo_free(R.fifo);
	for (int i = 0; i < NSLOT; i++)
		free(R.slots[i].buf);
	free(R.aring);
	free(R.planes);
	free(R.xmap);
	free(R.ymap);
	free(R.aconv[0]);
	free(R.aconv[1]);
	bool failed = R.failed;
	memset(&R, 0, sizeof(R));
	R.failed = failed;
}

bool rec_start(const char *path, int w, int h, enum rec_pix fmt, int rotation, float aspect,
	       double fps, double sample_rate)
{
	if (R.active || w <= 0 || h <= 0)
		return false;
	memset(&R, 0, sizeof(R));
	av_log_set_level(getenv("PINGO_REC_DEBUG") ? AV_LOG_DEBUG : AV_LOG_ERROR);
	R.fmt = fmt;
	R.rot = rotation & 3;
	R.bw = R.rot & 1 ? h : w;
	R.bh = R.rot & 1 ? w : h;
	R.s = R.bw <= 400 && R.bh <= 300 ? 2 : 1;
	R.ow = (R.bw * R.s + 1) & ~1;
	R.oh = (R.bh * R.s + 1) & ~1;
	snprintf(R.dir, sizeof(R.dir), "%s", path);
	char *sl = strrchr(R.dir, '/');
	if (sl)
		*sl = 0;
	if (fps <= 0)
		fps = 60;
	int arate = sample_rate > 1000 ? (int)(sample_rate + 0.5) : 0;

	const AVCodec *vc = avcodec_find_encoder_by_name("libx264");
	const AVCodec *ac = avcodec_find_encoder_by_name("aac");
	if (!vc || !ac || avformat_alloc_output_context2(&R.oc, NULL, "mp4", path) < 0)
		goto fail;

	/* vídeo */
	R.venc = avcodec_alloc_context3(vc);
	R.venc->width = R.ow;
	R.venc->height = R.oh;
	R.venc->pix_fmt = AV_PIX_FMT_YUV420P;
	R.venc->framerate = av_d2q(fps, 100000);
	/* 90 kHz: o fps do core quase nunca é redondo (SNES 60,0988) e uma base
	 * 1/fps arredondada pelo MP4 dava dois quadros no mesmo instante */
	R.venc->time_base = (AVRational){ 1, 90000 };
	R.fps = fps;
	R.venc->gop_size = (int)(fps * 2);
	R.venc->max_b_frames = 0;
	R.venc->thread_count = 3; /* fatias (zerolatency): sem atraso de quadros */
	R.venc->color_range = AVCOL_RANGE_MPEG;
	R.venc->colorspace = AVCOL_SPC_SMPTE170M;
	R.venc->color_primaries = AVCOL_PRI_SMPTE170M;
	R.venc->color_trc = AVCOL_TRC_SMPTE170M;
	float a = aspect > 0 ? aspect : (float)R.bw / R.bh;
	double sar = a / ((double)R.ow / R.oh);
	R.venc->sample_aspect_ratio = sar > 0.99 && sar < 1.01 ? (AVRational){ 1, 1 } : av_d2q(sar, 255);
	av_opt_set(R.venc->priv_data, "preset", "ultrafast", 0);
	av_opt_set(R.venc->priv_data, "tune", "zerolatency", 0);
	av_opt_set(R.venc->priv_data, "crf", "23", 0);
	if (R.oc->oformat->flags & AVFMT_GLOBALHEADER)
		R.venc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	/* As threads do x264 nascem aqui e herdam a afinidade: núcleos 1 a 3. O
	 * núcleo 0 fica só para o jogo (o laço principal pode usar qualquer um) */
	cpu_set_t all, enc;
	pthread_getaffinity_np(pthread_self(), sizeof(all), &all);
	CPU_ZERO(&enc);
	for (int c = 1; c < 4; c++)
		CPU_SET(c, &enc);
	pthread_setaffinity_np(pthread_self(), sizeof(enc), &enc);
	int vr = avcodec_open2(R.venc, vc, NULL);
	pthread_setaffinity_np(pthread_self(), sizeof(all), &all);
	if (vr < 0)
		goto fail;
	R.vst = avformat_new_stream(R.oc, NULL);
	if (!R.vst || avcodec_parameters_from_context(R.vst->codecpar, R.venc) < 0)
		goto fail;
	R.vst->time_base = R.venc->time_base;
	R.vst->sample_aspect_ratio = R.venc->sample_aspect_ratio;

	/* som (o core sem som: só vídeo) */
	if (arate) {
		R.aenc = avcodec_alloc_context3(ac);
		R.aenc->sample_fmt = AV_SAMPLE_FMT_FLTP;
		R.aenc->sample_rate = AUDIO_OUT;
		av_channel_layout_default(&R.aenc->ch_layout, 2);
		R.aenc->bit_rate = 128000;
		R.aenc->time_base = (AVRational){ 1, AUDIO_OUT };
		if (R.oc->oformat->flags & AVFMT_GLOBALHEADER)
			R.aenc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
		if (avcodec_open2(R.aenc, ac, NULL) < 0)
			goto fail;
		R.ast = avformat_new_stream(R.oc, NULL);
		if (!R.ast || avcodec_parameters_from_context(R.ast->codecpar, R.aenc) < 0)
			goto fail;
		R.ast->time_base = R.aenc->time_base;
		AVChannelLayout st2 = AV_CHANNEL_LAYOUT_STEREO;
		if (swr_alloc_set_opts2(&R.swr, &st2, AV_SAMPLE_FMT_FLTP, AUDIO_OUT, &st2,
					AV_SAMPLE_FMT_S16, arate, 0, NULL) < 0 || swr_init(R.swr) < 0)
			goto fail;
		R.fifo = av_audio_fifo_alloc(AV_SAMPLE_FMT_FLTP, 2, 4096);
		R.aframe = av_frame_alloc();
		if (!R.fifo || !R.aframe)
			goto fail;
		R.aframe->format = AV_SAMPLE_FMT_FLTP;
		R.aframe->sample_rate = AUDIO_OUT;
		R.aframe->nb_samples = R.aenc->frame_size;
		av_channel_layout_copy(&R.aframe->ch_layout, &R.aenc->ch_layout);
		if (av_frame_get_buffer(R.aframe, 0) < 0)
			goto fail;
		R.acap = (size_t)arate * 2;
		R.aring = malloc(R.acap * 4);
		if (!R.aring)
			goto fail;
	}

	R.vframe = av_frame_alloc();
	R.pkt = av_packet_alloc();
	R.planes = malloc(6 * (size_t)(R.bw + 1));
	R.xmap = malloc(sizeof(int) * (size_t)R.bw);
	R.ymap = malloc(sizeof(int) * (size_t)R.bh);
	if (!R.vframe || !R.pkt || !R.planes || !R.xmap || !R.ymap)
		goto fail;
	R.vframe->format = AV_PIX_FMT_YUV420P;
	R.vframe->width = R.ow;
	R.vframe->height = R.oh;
	if (av_frame_get_buffer(R.vframe, 0) < 0)
		goto fail;

	if (avio_open(&R.oc->pb, path, AVIO_FLAG_WRITE) < 0 || avformat_write_header(R.oc, NULL) < 0)
		goto fail;

	pthread_mutex_init(&R.mu, NULL);
	pthread_cond_init(&R.cv, NULL);
	if (pthread_create(&R.th, NULL, rec_thread, NULL) != 0)
		goto fail;
	R.active = true;
	fprintf(stderr, "gravar: %s, %dx%d (jogo %dx%d, %dx), %.2f fps, som %d Hz\n", path, R.ow,
		R.oh, R.bw, R.bh, R.s, fps, arate);
	return true;
fail:
	fprintf(stderr, "gravar: não deu para começar %s\n", path);
	if (R.oc && R.oc->pb) {
		avio_closep(&R.oc->pb);
		unlink(path);
	}
	R.failed = false;
	cleanup();
	return false;
}

void rec_video(const void *data, int w, int h, size_t pitch)
{
	if (!R.active)
		return;
	int64_t pts = R.vpts++;
	if (!data)
		return; /* quadro repetido: o anterior fica mais tempo na tela */
	pthread_mutex_lock(&R.mu);
	bool full = R.count == NSLOT || R.stop;
	int idx = (R.head + R.count) % NSLOT;
	pthread_mutex_unlock(&R.mu);
	if (full) {
		R.drops++;
		return;
	}
	/* o lugar idx é só nosso até o count++ */
	struct slot *sl = &R.slots[idx];
	size_t row = (size_t)w * (R.fmt == REC_XRGB8888 ? 4 : 2), need = row * h;
	if (sl->cap < need) {
		free(sl->buf);
		sl->buf = malloc(need);
		sl->cap = sl->buf ? need : 0;
		if (!sl->buf)
			return;
	}
	for (int y = 0; y < h; y++)
		memcpy(sl->buf + y * row, (const uint8_t *)data + y * pitch, row);
	sl->w = w;
	sl->h = h;
	sl->pitch = row;
	sl->pts = pts;
	pthread_mutex_lock(&R.mu);
	R.count++;
	pthread_cond_signal(&R.cv);
	pthread_mutex_unlock(&R.mu);
}

void rec_audio(const int16_t *data, size_t frames)
{
	if (!R.active || !R.aring)
		return;
	pthread_mutex_lock(&R.mu);
	if (!R.stop) {
		for (size_t i = 0; i < frames && R.acount < R.acap; i++, R.acount++)
			memcpy(R.aring + ((R.ahead + R.acount) % R.acap) * 2, data + i * 2, 4);
		if (R.acount >= 1024)
			pthread_cond_signal(&R.cv);
	}
	pthread_mutex_unlock(&R.mu);
}

void rec_stop(void)
{
	if (!R.active)
		return;
	pthread_mutex_lock(&R.mu);
	R.stop = true;
	pthread_cond_signal(&R.cv);
	pthread_mutex_unlock(&R.mu);
	pthread_join(R.th, NULL);
	fprintf(stderr, "gravar: fim, %lld quadros, %u descartados%s; por quadro: cores %.2f ms, x264 %.2f ms\n",
		(long long)R.vpts, R.drops, R.failed ? ", com erro" : "",
		R.n_enc ? R.t_yuv / R.n_enc : 0, R.n_enc ? R.t_x264 / R.n_enc : 0);
	pthread_mutex_destroy(&R.mu);
	pthread_cond_destroy(&R.cv);
	cleanup(); /* R.active = false; R.failed fica até a próxima */
}

#endif
