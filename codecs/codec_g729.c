/*
 * Hardened G.729A/B codec translator for Asterisk 18 / 20 / 22 using bundled Bcg729.
 *
 * Derived from arkadijs/asterisk-g72x (Arkadi Shishlov and contributors) and
 * BelledonneCommunications/bcg729 (Belledonne Communications SARL).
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
 * SPDX-FileCopyrightText: 2024 Arkadi Shishlov <arkadi.shishlov@gmail.com>
 * SPDX-FileCopyrightText: 2026 Mahir Gul and AiPBX Contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef AST_MODULE_SELF_SYM
#define AST_MODULE_SELF_SYM __internal_codec_g729_self
#endif

#ifndef AST_MODULE
#define AST_MODULE "codec_g729"
#endif

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <asterisk.h>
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

struct g729_coder_pvt {
	void *coder;
	int16_t buf[G729_BUFFER_SAMPLES]; /* 1 second of 8 kHz signed linear audio (encoder only) */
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

static inline void stat_sub(uint64_t *counter, uint64_t delta)
{
	__atomic_fetch_sub(counter, delta, __ATOMIC_RELAXED);
}

static inline uint64_t stat_load(const uint64_t *counter)
{
	return __atomic_load_n(counter, __ATOMIC_RELAXED);
}

static inline void stat_store(uint64_t *counter, uint64_t value)
{
	__atomic_store_n(counter, value, __ATOMIC_RELAXED);
}

/* ---- lifecycle --------------------------------------------------------- */

static int lintog729_new(struct ast_trans_pvt *pvt)
{
	struct g729_coder_pvt *state = pvt->pvt;

	/* VAD disabled (0): Asterisk expects continuous 10-byte frames unless
	 * Annex B DTX is explicitly negotiated and paced by the channel driver.
	 */
	state->coder = initBcg729EncoderChannel(0);
	if (!state->coder) {
		ast_log(LOG_ERROR, "Failed to allocate Bcg729 encoder channel\n");
		return -1;
	}
	stat_add(&g729_stats.active_encoders, 1);
	return 0;
}

static int g729tolin_new(struct ast_trans_pvt *pvt)
{
	struct g729_coder_pvt *state = pvt->pvt;

	state->coder = initBcg729DecoderChannel();
	if (!state->coder) {
		ast_log(LOG_ERROR, "Failed to allocate Bcg729 decoder channel\n");
		return -1;
	}
	stat_add(&g729_stats.active_decoders, 1);
	return 0;
}

static void lintog729_destroy(struct ast_trans_pvt *pvt)
{
	struct g729_coder_pvt *state = pvt->pvt;

	if (state && state->coder) {
		closeBcg729EncoderChannel(state->coder);
		state->coder = NULL;
		stat_sub(&g729_stats.active_encoders, 1);
	}
}

static void g729tolin_destroy(struct ast_trans_pvt *pvt)
{
	struct g729_coder_pvt *state = pvt->pvt;

	if (state && state->coder) {
		closeBcg729DecoderChannel(state->coder);
		state->coder = NULL;
		stat_sub(&g729_stats.active_decoders, 1);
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
		.data.ptr = ex_g729,
	};

	f.subclass.format = ast_format_g729;
	return &f;
}

/* ---- transcoding callbacks --------------------------------------------- */

static int g729tolin_framein(struct ast_trans_pvt *pvt, struct ast_frame *f)
{
	struct g729_coder_pvt *state = pvt->pvt;
	struct g729_decode_result res;
	int max_samples;
	int rc;

	if (!state || !state->coder || !f) {
		return -1;
	}

	max_samples = pvt->t->buf_size / (int)sizeof(int16_t);
	if (max_samples > G729_BUFFER_SAMPLES) {
		max_samples = G729_BUFFER_SAMPLES;
	}

	rc = g729_core_decode_frame(
		state->coder,
		f->data.ptr,
		f->datalen,
		f->samples,
		pvt->outbuf.i16,
		pvt->samples,
		max_samples,
		&res);

	if (res.speech_frames > 0) {
		stat_add(&g729_stats.decoded_speech_frames, (uint64_t)res.speech_frames);
	}
	if (res.sid_frames > 0) {
		stat_add(&g729_stats.decoded_sid_frames, (uint64_t)res.sid_frames);
	}
	if (res.plc_frames > 0) {
		stat_add(&g729_stats.decoded_plc_frames, (uint64_t)res.plc_frames);
	}
	if (res.malformed) {
		stat_add(&g729_stats.malformed_packets, 1);
		ast_debug(1, "G.729 ignored malformed/truncated payload length %d\n", f->datalen);
	}

	if (res.samples_written > 0) {
		pvt->samples += res.samples_written;
		pvt->datalen += res.samples_written * (int)sizeof(int16_t);
	}

	if (rc < 0) {
		if (res.overflow) {
			stat_add(&g729_stats.overflow_drops, 1);
			ast_log(LOG_WARNING, "G.729 decoder out of buffer space\n");
		}
		return -1;
	}

	return 0;
}

static int lintog729_framein(struct ast_trans_pvt *pvt, struct ast_frame *f)
{
	struct g729_coder_pvt *state = pvt->pvt;

	if (!state || !state->coder || !f) {
		return -1;
	}

	if (g729_core_append_slin(
			state->buf,
			&pvt->samples,
			G729_BUFFER_SAMPLES,
			f->data.ptr,
			f->datalen,
			f->samples) < 0) {
		stat_add(&g729_stats.overflow_drops, 1);
		ast_log(LOG_WARNING,
			"G.729 encoder rejected frame (datalen=%d, samples=%d, buffered=%d)\n",
			f->datalen, f->samples, pvt->samples);
		return -1;
	}

	return 0;
}

static struct ast_frame *lintog729_frameout(struct ast_trans_pvt *pvt)
{
	struct g729_coder_pvt *state = pvt->pvt;
	int datalen = 0;
	int samples = 0;
	int frames;

	if (!state || !state->coder) {
		return NULL;
	}
	if (pvt->samples < G729_SAMPLES) {
		return NULL;
	}

	frames = g729_core_encode_buffered(
		state->coder,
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
	.desc_size = offsetof(struct g729_coder_pvt, buf),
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
	.desc_size = sizeof(struct g729_coder_pvt),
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
	ast_cli(a->fd, "  Active encoders      : %" PRIu64 "\n", stat_load(&g729_stats.active_encoders));
	ast_cli(a->fd, "  Active decoders      : %" PRIu64 "\n", stat_load(&g729_stats.active_decoders));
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
	if (ast_register_translator(&g729tolin)) {
		ast_log(LOG_ERROR, "Failed to register g729tolin translator\n");
		return AST_MODULE_LOAD_DECLINE;
	}

	if (ast_register_translator(&lintog729)) {
		ast_log(LOG_ERROR, "Failed to register lintog729 translator\n");
		ast_unregister_translator(&g729tolin);
		return AST_MODULE_LOAD_DECLINE;
	}

	if (ast_cli_register_multiple(cli_g729, ARRAY_LEN(cli_g729))) {
		ast_log(LOG_ERROR, "Failed to register G.729 CLI commands\n");
		ast_unregister_translator(&lintog729);
		ast_unregister_translator(&g729tolin);
		return AST_MODULE_LOAD_DECLINE;
	}

	return AST_MODULE_LOAD_SUCCESS;
}

static int unload_module(void)
{
	int res = 0;

	ast_cli_unregister_multiple(cli_g729, ARRAY_LEN(cli_g729));
	res |= ast_unregister_translator(&lintog729);
	res |= ast_unregister_translator(&g729tolin);
	return res;
}

AST_MODULE_INFO(ASTERISK_GPL_KEY, AST_MODFLAG_DEFAULT,
	"G.729A/B Coder/Decoder (AiPBX hardened Bcg729 1.1.2)",
	.load = load_module,
	.unload = unload_module,
);
