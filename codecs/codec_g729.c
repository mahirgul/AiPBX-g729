/*
 * Hardened G.729A/B codec translator for Asterisk 18 / 20 / 22 using bundled Bcg729.
 *
 * Derived from arkadijs/asterisk-g72x (Arkadi Shishlov and contributors) and
 * BelledonneCommunications/bcg729 (Belledonne Communications SARL).
 * Modified 2026 by Mahir Gul and AiPBX Contributors: hardened Asterisk 18/20/22
 * translator wrapper with typed private state, atomic counters, unload-while-in-use
 * protection, and bounded framing via g729_core.h.
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later
 * version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program. If not, see <https://www.gnu.org/licenses/>.
 *
 * SPDX-FileCopyrightText: Arkadi Shishlov <arkadi.shishlov@gmail.com> and contributors
 * SPDX-FileCopyrightText: 2026 Mahir Gul and AiPBX Contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef AST_MODULE_SELF_SYM
#define AST_MODULE_SELF_SYM __internal_codec_g729_self
#endif

#ifndef AST_MODULE
#define AST_MODULE "codec_g729"
#endif

/* <asterisk.h> must precede libc headers so asterisk/autoconfig.h defines
 * _GNU_SOURCE before glibc evaluates <features.h>.
 */
#include <asterisk.h>

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <asterisk/cli.h>
#include <asterisk/format_cache.h>
#include <asterisk/frame.h>
#include <asterisk/logger.h>
#include <asterisk/module.h>
#include <asterisk/slin.h>
#include <asterisk/translate.h>
#include <asterisk/utils.h>

#include "ex_g729.h"
#include "g729_core.h"

struct g729_dec_pvt {
	bcg729DecoderChannelContextStruct *dec;
	int lost_run; /* consecutive lost packets reported by the core */
};

struct g729_enc_pvt {
	bcg729EncoderChannelContextStruct *enc;
	int16_t buf[G729_BUFFER_SAMPLES]; /* 1 second of 8 kHz signed linear audio */
};

/* Lock-free atomic statistics replacing legacy racy frame_sizes heap pointer. */
static struct {
	uint64_t active_encoders;
	uint64_t active_decoders;
	uint64_t encoded_frames;
	uint64_t decoded_speech_frames;
	uint64_t decoded_sid_frames;
	uint64_t decoded_plc_frames;
	uint64_t malformed_packets;
	uint64_t overflow_drops;
} g729_stats;

static inline void stat_add(uint64_t *counter, uint64_t delta)
{
	__atomic_fetch_add(counter, delta, __ATOMIC_RELAXED);
}

static inline uint64_t stat_load(const uint64_t *counter)
{
	return __atomic_load_n(counter, __ATOMIC_RELAXED);
}

static inline void stat_store(uint64_t *counter, uint64_t value)
{
	__atomic_store_n(counter, value, __ATOMIC_RELAXED);
}

/* Sequentially-consistent helpers for active instance gauges checked on unload. */
static inline void active_inc(uint64_t *counter)
{
	__atomic_fetch_add(counter, 1, __ATOMIC_SEQ_CST);
}

static inline void active_dec(uint64_t *counter)
{
	__atomic_fetch_sub(counter, 1, __ATOMIC_SEQ_CST);
}

static inline uint64_t active_load(const uint64_t *counter)
{
	return __atomic_load_n(counter, __ATOMIC_SEQ_CST);
}

/* ---- lifecycle --------------------------------------------------------- */

static int lintog729_new(struct ast_trans_pvt *pvt)
{
	struct g729_enc_pvt *state = pvt->pvt;

	/* Increment active counter BEFORE init so a concurrent unload_module()
	 * can never observe 0 while a channel thread is inside newpvt.
	 */
	active_inc(&g729_stats.active_encoders);
	/* VAD disabled (0): Asterisk expects continuous 10-byte frames unless
	 * Annex B DTX is explicitly negotiated and paced by the channel driver.
	 */
	state->enc = initBcg729EncoderChannel(0);
	if (!state->enc) {
		active_dec(&g729_stats.active_encoders);
		ast_log(LOG_ERROR, "Failed to allocate Bcg729 encoder channel\n");
		return -1;
	}
	return 0;
}

static int g729tolin_new(struct ast_trans_pvt *pvt)
{
	struct g729_dec_pvt *state = pvt->pvt;

	active_inc(&g729_stats.active_decoders);
	state->dec = initBcg729DecoderChannel();
	if (!state->dec) {
		active_dec(&g729_stats.active_decoders);
		ast_log(LOG_ERROR, "Failed to allocate Bcg729 decoder channel\n");
		return -1;
	}
	return 0;
}

static void lintog729_destroy(struct ast_trans_pvt *pvt)
{
	struct g729_enc_pvt *state = pvt->pvt;

	if (state && state->enc) {
		closeBcg729EncoderChannel(state->enc);
		state->enc = NULL;
		active_dec(&g729_stats.active_encoders);
	}
}

static void g729tolin_destroy(struct ast_trans_pvt *pvt)
{
	struct g729_dec_pvt *state = pvt->pvt;

	if (state && state->dec) {
		closeBcg729DecoderChannel(state->dec);
		state->dec = NULL;
		active_dec(&g729_stats.active_decoders);
	}
}

/* ---- sample frames ----------------------------------------------------- */

static struct ast_frame *g729tolin_sample(void)
{
	static struct ast_frame f = {
		.frametype = AST_FRAME_VOICE,
		.datalen = sizeof(ex_g729),
		.samples = G729_SAMPLES,
		.mallocd = 0,
		.offset = 0,
		.src = __PRETTY_FUNCTION__,
		.data.ptr = (void *)ex_g729,
	};

	__atomic_store_n(&f.subclass.format, ast_format_g729, __ATOMIC_RELAXED);
	return &f;
}

/* ---- transcoding callbacks --------------------------------------------- */

static int g729tolin_framein(struct ast_trans_pvt *pvt, struct ast_frame *f)
{
	struct g729_dec_pvt *state = pvt->pvt;
	struct g729_decode_result res;
	int max_samples;
	int rc;

	if (!state || !state->dec || !f) {
		return -1;
	}

	if (g729_core_skip_lost(&state->lost_run, f->datalen, f->seqno)) {
		return 0;
	}

	max_samples = pvt->t->buf_size / (int)sizeof(int16_t);
	if (max_samples > G729_BUFFER_SAMPLES) {
		max_samples = G729_BUFFER_SAMPLES;
	}

	rc = g729_core_decode_frame(
		state->dec,
		f->data.ptr,
		f->datalen,
		f->samples,
		pvt->outbuf.i16,
		pvt->samples,
		max_samples,
		&res);

	if (res.malformed) {
		stat_add(&g729_stats.malformed_packets, 1);
		ast_debug(1, "G.729 ignored malformed/truncated payload length %d\n", f->datalen);
	}

	if (rc < 0) {
		if (res.overflow) {
			stat_add(&g729_stats.overflow_drops, 1);
			ast_log(LOG_WARNING, "G.729 decoder out of buffer space\n");
		}
		return -1;
	}

	if (res.speech_frames > 0) {
		stat_add(&g729_stats.decoded_speech_frames, (uint64_t)res.speech_frames);
	}
	if (res.sid_frames > 0) {
		stat_add(&g729_stats.decoded_sid_frames, (uint64_t)res.sid_frames);
	}
	if (res.plc_frames > 0) {
		stat_add(&g729_stats.decoded_plc_frames, (uint64_t)res.plc_frames);
	}

	if (res.samples_written > 0) {
		pvt->samples += res.samples_written;
		pvt->datalen += res.samples_written * (int)sizeof(int16_t);
	}

	return 0;
}

static int lintog729_framein(struct ast_trans_pvt *pvt, struct ast_frame *f)
{
	struct g729_enc_pvt *state = pvt->pvt;
	int is_overflow = 0;

	if (!state || !state->enc || !f) {
		return -1;
	}

	if (g729_core_append_slin_checked(
			state->buf,
			&pvt->samples,
			G729_BUFFER_SAMPLES,
			f->data.ptr,
			f->datalen,
			f->samples,
			&is_overflow) < 0) {
		if (is_overflow) {
			stat_add(&g729_stats.overflow_drops, 1);
			ast_log(LOG_WARNING,
				"G.729 encoder buffer overflow (datalen=%d, samples=%d, buffered=%d)\n",
				f->datalen, f->samples, pvt->samples);
		} else {
			stat_add(&g729_stats.malformed_packets, 1);
			ast_log(LOG_WARNING,
				"G.729 encoder rejected malformed frame (datalen=%d, samples=%d, buffered=%d)\n",
				f->datalen, f->samples, pvt->samples);
		}
		return -1;
	}

	return 0;
}

static struct ast_frame *lintog729_frameout(struct ast_trans_pvt *pvt)
{
	struct g729_enc_pvt *state = pvt->pvt;
	int datalen = 0;
	int samples = 0;
	int frames;

	if (!state || !state->enc) {
		return NULL;
	}
	if (pvt->samples < G729_SAMPLES) {
		return NULL;
	}

	frames = g729_core_encode_buffered(
		state->enc,
		state->buf,
		&pvt->samples,
		pvt->outbuf.uc,
		pvt->t->buf_size,
		&datalen,
		&samples);

	if (frames <= 0 || datalen <= 0) {
		return NULL;
	}

	stat_add(&g729_stats.encoded_frames, (uint64_t)frames);
	return ast_trans_frameout(pvt, datalen, samples);
}

/* ---- translators ------------------------------------------------------- */

static struct ast_translator g729tolin = {
	.name = "g729tolin",
	.src_codec = {
		.name = "g729",
		.type = AST_MEDIA_TYPE_AUDIO,
		.sample_rate = 8000,
	},
	.dst_codec = {
		.name = "slin",
		.type = AST_MEDIA_TYPE_AUDIO,
		.sample_rate = 8000,
	},
	.newpvt = g729tolin_new,
	.framein = g729tolin_framein,
	.destroy = g729tolin_destroy,
	.sample = g729tolin_sample,
	.desc_size = sizeof(struct g729_dec_pvt),
	.buffer_samples = G729_BUFFER_SAMPLES,
	.buf_size = G729_BUFFER_SAMPLES * (int)sizeof(int16_t),
	.native_plc = 1,
};

static struct ast_translator lintog729 = {
	.name = "lintog729",
	.src_codec = {
		.name = "slin",
		.type = AST_MEDIA_TYPE_AUDIO,
		.sample_rate = 8000,
	},
	.dst_codec = {
		.name = "g729",
		.type = AST_MEDIA_TYPE_AUDIO,
		.sample_rate = 8000,
	},
	.newpvt = lintog729_new,
	.framein = lintog729_framein,
	.frameout = lintog729_frameout,
	.destroy = lintog729_destroy,
	.sample = slin8_sample,
	.desc_size = sizeof(struct g729_enc_pvt),
	.buffer_samples = G729_BUFFER_SAMPLES,
	.buf_size = G729_OUTBUF_BYTES,
};

/* ---- CLI --------------------------------------------------------------- */

static char *handle_cli_g729_show_stats(struct ast_cli_entry *e, int cmd, struct ast_cli_args *a)
{
	switch (cmd) {
	case CLI_INIT:
		e->command = "g729 show stats";
		e->usage =
			"Usage: g729 show stats\n"
			"       Display G.729A/B (Bcg729) codec translator statistics.\n";
		return NULL;
	case CLI_GENERATE:
		return NULL;
	}

	if (a->argc != 3) {
		return CLI_SHOWUSAGE;
	}

	ast_cli(a->fd, "G.729A/B (AiPBX bundled Bcg729 1.1.2)\n");
	ast_cli(a->fd, "  Active encoders      : %" PRIu64 "\n", active_load(&g729_stats.active_encoders));
	ast_cli(a->fd, "  Active decoders      : %" PRIu64 "\n", active_load(&g729_stats.active_decoders));
	ast_cli(a->fd, "  Encoded frames       : %" PRIu64 "\n", stat_load(&g729_stats.encoded_frames));
	ast_cli(a->fd, "  Decoded speech frames: %" PRIu64 "\n", stat_load(&g729_stats.decoded_speech_frames));
	ast_cli(a->fd, "  Decoded SID frames   : %" PRIu64 "\n", stat_load(&g729_stats.decoded_sid_frames));
	ast_cli(a->fd, "  PLC / CNG erasures   : %" PRIu64 "\n", stat_load(&g729_stats.decoded_plc_frames));
	ast_cli(a->fd, "  Malformed packets    : %" PRIu64 "\n", stat_load(&g729_stats.malformed_packets));
	ast_cli(a->fd, "  Overflow drops       : %" PRIu64 "\n", stat_load(&g729_stats.overflow_drops));
	return CLI_SUCCESS;
}

static char *handle_cli_g729_reset_stats(struct ast_cli_entry *e, int cmd, struct ast_cli_args *a)
{
	switch (cmd) {
	case CLI_INIT:
		e->command = "g729 reset stats";
		e->usage =
			"Usage: g729 reset stats\n"
			"       Reset G.729 frame counters (keeps active channel counts).\n";
		return NULL;
	case CLI_GENERATE:
		return NULL;
	}

	if (a->argc != 3) {
		return CLI_SHOWUSAGE;
	}

	stat_store(&g729_stats.encoded_frames, 0);
	stat_store(&g729_stats.decoded_speech_frames, 0);
	stat_store(&g729_stats.decoded_sid_frames, 0);
	stat_store(&g729_stats.decoded_plc_frames, 0);
	stat_store(&g729_stats.malformed_packets, 0);
	stat_store(&g729_stats.overflow_drops, 0);
	ast_cli(a->fd, "G.729 frame counters reset.\n");
	return CLI_SUCCESS;
}

static struct ast_cli_entry cli_g729[] = {
	AST_CLI_DEFINE(handle_cli_g729_show_stats, "Display G.729 codec statistics"),
	AST_CLI_DEFINE(handle_cli_g729_reset_stats, "Reset G.729 codec frame counters"),
};

/* ---- module registration ----------------------------------------------- */

static int load_module(void)
{
	if (ast_cli_register_multiple(cli_g729, ARRAY_LEN(cli_g729))) {
		ast_log(LOG_ERROR, "Failed to register G.729 CLI commands\n");
		return AST_MODULE_LOAD_DECLINE;
	}

	if (ast_register_translator(&g729tolin)) {
		ast_log(LOG_ERROR, "Failed to register g729tolin translator\n");
		ast_cli_unregister_multiple(cli_g729, ARRAY_LEN(cli_g729));
		return AST_MODULE_LOAD_DECLINE;
	}

	if (ast_register_translator(&lintog729)) {
		ast_log(LOG_ERROR, "Failed to register lintog729 translator\n");
		ast_unregister_translator(&g729tolin);
		ast_cli_unregister_multiple(cli_g729, ARRAY_LEN(cli_g729));
		return AST_MODULE_LOAD_DECLINE;
	}

	return AST_MODULE_LOAD_SUCCESS;
}

static int unload_module(void)
{
	uint64_t enc;
	uint64_t dec;
	int unreg_lin;
	int unreg_g729;

	/* Refuse unload (including AST_FORCE_FIRM) while channels are active so
	 * Asterisk aborts before dlclose() instead of unmapping live callbacks.
	 */
	enc = active_load(&g729_stats.active_encoders);
	dec = active_load(&g729_stats.active_decoders);
	if (enc > 0 || dec > 0) {
		ast_log(LOG_WARNING,
			"Refusing to unload codec_g729 while active (encoders=%" PRIu64 ", decoders=%" PRIu64 ")\n",
			enc, dec);
		return -1;
	}

	unreg_lin = ast_unregister_translator(&lintog729);
	unreg_g729 = ast_unregister_translator(&g729tolin);

	/* Re-check after removing both translators from the matrix: if a concurrent
	 * ast_translator_build_path() slipped in during AST_FORCE_SOFT before
	 * ast_unregister_translator() took the matrix write lock, restore
	 * registrations and abort unload before dlclose().
	 */
	enc = active_load(&g729_stats.active_encoders);
	dec = active_load(&g729_stats.active_decoders);
	if (enc > 0 || dec > 0 || unreg_lin != 0 || unreg_g729 != 0) {
		ast_log(LOG_WARNING,
			"Aborting codec_g729 unload (encoders=%" PRIu64 ", decoders=%" PRIu64 ", unreg_lin=%d, unreg_g729=%d)\n",
			enc, dec, unreg_lin, unreg_g729);
		if (unreg_g729 == 0 && ast_register_translator(&g729tolin)) {
			ast_log(LOG_ERROR, "Failed to re-register g729tolin after aborted unload\n");
		}
		if (unreg_lin == 0 && ast_register_translator(&lintog729)) {
			ast_log(LOG_ERROR, "Failed to re-register lintog729 after aborted unload\n");
		}
		return -1;
	}

	ast_cli_unregister_multiple(cli_g729, ARRAY_LEN(cli_g729));
	return 0;
}

AST_MODULE_INFO(ASTERISK_GPL_KEY, AST_MODFLAG_DEFAULT,
	"G.729A/B Coder/Decoder (AiPBX hardened Bcg729 1.1.2)",
	.support_level = AST_MODULE_SUPPORT_EXTENDED,
	.load = load_module,
	.unload = unload_module,
);
