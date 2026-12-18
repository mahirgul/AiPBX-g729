/*
 * Unit and memory-safety test suite for AiPBX G.729 core framing & Bcg729 1.1.2.
 * Intended to be run both normally and under -fsanitize=address,undefined.
 *
 * SPDX-FileCopyrightText: 2026 Mahir Gul and AiPBX Contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ex_g729.h"
#include "g729_core.h"

static void fill_sine_8k(int16_t *pcm, int samples, double hz, double amp)
{
	int i;
	for (i = 0; i < samples; i++) {
		double s = amp * sin(2.0 * 3.14159265358979323846 * hz * (double)i / 8000.0);
		pcm[i] = (int16_t)s;
	}
}

static void test_roundtrip_speech(void)
{
	bcg729EncoderChannelContextStruct *enc = initBcg729EncoderChannel(0);
	bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
	int16_t in_pcm[240]; /* 30 ms */
	int16_t buf[G729_BUFFER_SAMPLES];
	int16_t out_pcm[240];
	uint8_t wire[G729_OUTBUF_BYTES];
	int pending = 0;
	int out_bytes = 0;
	int consumed = 0;
	struct g729_decode_result dres;
	int64_t energy = 0;
	int i;

	assert(enc != NULL);
	assert(dec != NULL);

	fill_sine_8k(in_pcm, 240, 1000.0, 12000.0);
	assert(g729_core_append_slin(buf, &pending, G729_BUFFER_SAMPLES, in_pcm, sizeof(in_pcm), 240) == 0);
	assert(pending == 240);

	assert(g729_core_encode_buffered(enc, buf, &pending, wire, sizeof(wire), &out_bytes, &consumed) == 3);
	assert(out_bytes == 30);
	assert(consumed == 240);
	assert(pending == 0);

	assert(g729_core_decode_frame(dec, wire, out_bytes, 240, out_pcm, 0, 240, &dres) == 0);
	assert(dres.samples_written == 240);
	assert(dres.speech_frames == 3);
	assert(dres.sid_frames == 0);
	assert(dres.plc_frames == 0);
	assert(dres.malformed == 0);

	for (i = 0; i < 240; i++) {
		energy += (int64_t)out_pcm[i] * (int64_t)out_pcm[i];
	}
	assert(energy > 1000000LL);

	closeBcg729EncoderChannel(enc);
	closeBcg729DecoderChannel(dec);
}

static void test_encoder_overflow_and_validation(void)
{
	int16_t buf[G729_BUFFER_SAMPLES];
	int16_t chunk[160];
	int pending = 0;
	int i;

	memset(chunk, 0x11, sizeof(chunk));

	/* Exact capacity fill: 50 * 160 = 8000 samples */
	for (i = 0; i < 50; i++) {
		assert(g729_core_append_slin(buf, &pending, G729_BUFFER_SAMPLES, chunk, sizeof(chunk), 160) == 0);
	}
	assert(pending == G729_BUFFER_SAMPLES);

	/* Next append MUST fail cleanly instead of overflowing heap */
	assert(g729_core_append_slin(buf, &pending, G729_BUFFER_SAMPLES, chunk, sizeof(chunk), 160) == -1);
	assert(pending == G729_BUFFER_SAMPLES);

	/* Empty no-op frame with NULL pointer is safe */
	pending = 0;
	assert(g729_core_append_slin(buf, &pending, G729_BUFFER_SAMPLES, NULL, 0, 0) == 0);

	/* Mismatched byte/sample count, negative lengths, NULL pointer rejected */
	assert(g729_core_append_slin(buf, &pending, G729_BUFFER_SAMPLES, NULL, 160, 80) == -1);
	assert(g729_core_append_slin(buf, &pending, G729_BUFFER_SAMPLES, chunk, 100, 80) == -1);
	assert(g729_core_append_slin(buf, &pending, G729_BUFFER_SAMPLES, chunk, -2, -1) == -1);
	assert(pending == 0);
}

static void test_encoder_output_buffer_bound(void)
{
	bcg729EncoderChannelContextStruct *enc = initBcg729EncoderChannel(0);
	int16_t buf[320];
	uint8_t small_out[20]; /* Room for only 2 G.729 frames (20 bytes) */
	int pending = 320;     /* 4 frames pending */
	int out_bytes = 0;
	int consumed = 0;

	fill_sine_8k(buf, 320, 600.0, 9000.0);

	/* First call encodes only 2 frames into 20-byte buffer and shifts remainder */
	assert(g729_core_encode_buffered(enc, buf, &pending, small_out, sizeof(small_out), &out_bytes, &consumed) == 2);
	assert(out_bytes == 20);
	assert(consumed == 160);
	assert(pending == 160);

	/* Second call drains remaining 2 frames */
	assert(g729_core_encode_buffered(enc, buf, &pending, small_out, sizeof(small_out), &out_bytes, &consumed) == 2);
	assert(out_bytes == 20);
	assert(consumed == 160);
	assert(pending == 0);

	closeBcg729EncoderChannel(enc);
}

static void test_decoder_malformed_and_truncated_packets(void)
{
	bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
	int16_t out_pcm[G729_BUFFER_SAMPLES];
	struct g729_decode_result dres;
	int bad_lens[] = { 1, 3, 4, 5, 6, 7, 8, 9 };
	size_t i;

	/* Exact-sized heap buffers so ASan catches even a 1-byte OOB read */
	for (i = 0; i < sizeof(bad_lens) / sizeof(bad_lens[0]); i++) {
		int len = bad_lens[i];
		uint8_t *pkt = malloc((size_t)len);
		assert(pkt != NULL);
		memset(pkt, 0x5a, (size_t)len);

		assert(g729_core_decode_frame(dec, pkt, len, 80, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == 0);
		assert(dres.malformed == 1);
		assert(dres.plc_frames == 1);
		assert(dres.samples_written == G729_SAMPLES);
		free(pkt);
	}

	/* Valid 10-byte speech + 1-byte trailing garbage (11 bytes):
	 * decodes 1 speech frame, flags malformed tail, never reads byte 11+.
	 */
	{
		uint8_t *pkt11 = malloc(11);
		assert(pkt11 != NULL);
		memcpy(pkt11, ex_g729, 10);
		pkt11[10] = 0xff;
		assert(g729_core_decode_frame(dec, pkt11, 11, 80, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == 0);
		assert(dres.speech_frames == 1);
		assert(dres.sid_frames == 0);
		assert(dres.malformed == 1);
		assert(dres.samples_written == G729_SAMPLES);
		free(pkt11);
	}

	/* Valid 10-byte speech + 2-byte Annex B SID (12 bytes) */
	{
		uint8_t *pkt12 = malloc(12);
		assert(pkt12 != NULL);
		memcpy(pkt12, ex_g729, 10);
		pkt12[10] = 0x24;
		pkt12[11] = 0x1e;
		assert(g729_core_decode_frame(dec, pkt12, 12, 160, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == 0);
		assert(dres.speech_frames == 1);
		assert(dres.sid_frames == 1);
		assert(dres.malformed == 0);
		assert(dres.samples_written == 160);
		free(pkt12);
	}

	/* Negative length and NULL non-empty payload rejected */
	assert(g729_core_decode_frame(dec, ex_g729, -1, 80, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == -1);
	assert(dres.malformed == 1);
	assert(g729_core_decode_frame(dec, NULL, 10, 80, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == -1);
	assert(dres.malformed == 1);

	closeBcg729DecoderChannel(dec);
}

static void test_plc_and_annex_b_cng_continuity(void)
{
	bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
	int16_t out_pcm[1600];
	struct g729_decode_result dres;
	uint8_t sid[2] = { 0x6a, 0x3c }; /* Non-zero comfort noise level */

	/* Active frame -> 20 ms lost packet (requested_samples=160 -> 2 PLC frames) */
	assert(g729_core_decode_frame(dec, ex_g729, 10, 80, out_pcm, 0, 1600, &dres) == 0);
	assert(dres.speech_frames == 1);

	assert(g729_core_decode_frame(dec, NULL, 0, 160, out_pcm, 80, 1600, &dres) == 0);
	assert(dres.plc_frames == 2);
	assert(dres.samples_written == 160);

	/* Huge requested_samples on PLC is capped at G729_MAX_PLC_FRAMES */
	assert(g729_core_decode_frame(dec, NULL, 0, 999999, out_pcm, 0, 1600, &dres) == 0);
	assert(dres.plc_frames == G729_MAX_PLC_FRAMES);
	assert(dres.samples_written == G729_MAX_PLC_FRAMES * G729_SAMPLES);

	/* Annex B SID frame followed by untransmitted DTX silence (datalen=0, bitStream=NULL) */
	assert(g729_core_decode_frame(dec, sid, 2, 80, out_pcm, 0, 1600, &dres) == 0);
	assert(dres.sid_frames == 1);
	assert(g729_core_decode_frame(dec, NULL, 0, 80, out_pcm, 80, 1600, &dres) == 0);
	assert(dres.plc_frames == 1);
	assert(dres.samples_written == 80);

	/* Decoder output buffer overflow protection */
	assert(g729_core_decode_frame(dec, ex_g729, 10, 80, out_pcm, 1560, 1600, &dres) == -1);
	assert(dres.overflow == 1);

	closeBcg729DecoderChannel(dec);
}

static void test_decoder_sample_frame_and_zero_division_regression(void)
{
	/* Exercise encoder on silence, DC, impulse, and high-amplitude square waves
	 * to ensure bcg729 1.1.2 LP2LSPConversion does not divide by zero.
	 */
	bcg729EncoderChannelContextStruct *enc = initBcg729EncoderChannel(1);
	int16_t pcm[80];
	uint8_t out[10];
	uint8_t len = 0;
	int k, i;

	for (k = 0; k < 200; k++) {
		for (i = 0; i < 80; i++) {
			if (k < 50) pcm[i] = 0;
			else if (k < 100) pcm[i] = 32767;
			else if (k < 150) pcm[i] = (i % 2) ? 30000 : -30000;
			else pcm[i] = (int16_t)((i == (k % 80)) ? 32000 : 0);
		}
		bcg729Encoder(enc, pcm, out, &len);
		assert(len == 0 || len == 2 || len == 10);
	}

	closeBcg729EncoderChannel(enc);
}

int main(void)
{
	test_roundtrip_speech();
	test_encoder_overflow_and_validation();
	test_encoder_output_buffer_bound();
	test_decoder_malformed_and_truncated_packets();
	test_plc_and_annex_b_cng_continuity();
	test_decoder_sample_frame_and_zero_division_regression();
	printf("All G.729 core & Bcg729 1.1.2 tests passed.\n");
	return 0;
}
