/*
 * Unit, regression, interoperability, and fuzz test suite for AiPBX G.729
 * core framing & hardened Bcg729 1.1.2.
 * Intended to be run both under -O3 -flto and under -fsanitize=address,undefined.
 *
 * SPDX-FileCopyrightText: 2026 Mahir Gul and AiPBX Contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ex_g729.h"
#include "g729_core.h"

/* Internal Bcg729 headers for targeted DSP unit & regression coverage. */
#include "typedef.h"
#include "codecParameters.h"
#include "basicOperationsMacros.h"
#include "utils.h"
#include "g729FixedPointMath.h"
#include "codebooks.h"
#include "cng.h"
#include "computeLP.h"
#include "decodeLSP.h"
#include "qLSP2LP.h"
#include "fixedCodebookSearch.h"

static uint64_t fuzz_rng_next(uint64_t *state)
{
	uint64_t x = *state;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	*state = x;
	return x;
}

static void fill_sine_8k(int16_t *pcm, int samples, double hz, double amp)
{
	int i;
	for (i = 0; i < samples; i++) {
		double s = amp * sin(2.0 * 3.14159265358979323846 * hz * (double)i / 8000.0);
		pcm[i] = (int16_t)s;
	}
}

static int64_t pcm_energy(const int16_t *pcm, int samples)
{
	int64_t e = 0;
	int i;
	for (i = 0; i < samples; i++) {
		e += (int64_t)pcm[i] * (int64_t)pcm[i];
	}
	return e;
}

static int pcm_peak(const int16_t *pcm, int samples)
{
	int pk = 0;
	int i;
	for (i = 0; i < samples; i++) {
		int v = pcm[i] < 0 ? -(int)pcm[i] : (int)pcm[i];
		if (v > pk) {
			pk = v;
		}
	}
	return pk;
}

static void test_roundtrip_speech(void)
{
	bcg729EncoderChannelContextStruct *enc = initBcg729EncoderChannel(0);
	bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
	bcg729EncoderChannelContextStruct *enc2 = initBcg729EncoderChannel(0);
	bcg729DecoderChannelContextStruct *dec2 = initBcg729DecoderChannel();
	int16_t in_pcm[240]; /* 30 ms */
	int16_t buf[G729_BUFFER_SAMPLES];
	int16_t out_pcm[240];
	int16_t out_pcm2[240];
	uint8_t wire[G729_OUTBUF_BYTES];
	uint8_t wire2[G729_OUTBUF_BYTES];
	int pending = 0;
	int out_bytes = 0;
	int consumed = 0;
	struct g729_decode_result dres;

	assert(enc != NULL && dec != NULL && enc2 != NULL && dec2 != NULL);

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
	assert(pcm_energy(out_pcm, 240) > 1000000LL);

	/* Deterministic repeatability across independent channel instances */
	assert(g729_core_append_slin(buf, &pending, G729_BUFFER_SAMPLES, in_pcm, sizeof(in_pcm), 240) == 0);
	assert(g729_core_encode_buffered(enc2, buf, &pending, wire2, sizeof(wire2), &out_bytes, &consumed) == 3);
	assert(memcmp(wire, wire2, 30) == 0);
	assert(g729_core_decode_frame(dec2, wire2, 30, 240, out_pcm2, 0, 240, &dres) == 0);
	assert(memcmp(out_pcm, out_pcm2, sizeof(out_pcm)) == 0);

	/* Sample benchmark frame ex_g729 decodes cleanly to non-silent audio */
	assert(g729_core_decode_frame(dec, ex_g729, sizeof(ex_g729), G729_SAMPLES, out_pcm, 0, G729_SAMPLES, &dres) == 0);
	assert(dres.speech_frames == 1);
	assert(pcm_energy(out_pcm, G729_SAMPLES) > 0);

	closeBcg729EncoderChannel(enc);
	closeBcg729DecoderChannel(dec);
	closeBcg729EncoderChannel(enc2);
	closeBcg729DecoderChannel(dec2);
}

static void test_encoder_overflow_and_validation(void)
{
	int16_t buf[G729_BUFFER_SAMPLES];
	int16_t chunk[160];
	int pending = 0;
	int is_overflow = 0;
	int i;

	memset(chunk, 0x11, sizeof(chunk));

	/* Exact capacity fill: 50 * 160 = 8000 samples */
	for (i = 0; i < 50; i++) {
		assert(g729_core_append_slin_checked(buf, &pending, G729_BUFFER_SAMPLES, chunk, sizeof(chunk), 160, &is_overflow) == 0);
		assert(is_overflow == 0);
	}
	assert(pending == G729_BUFFER_SAMPLES);

	/* Next append MUST fail cleanly with is_overflow=1 instead of overflowing heap */
	assert(g729_core_append_slin_checked(buf, &pending, G729_BUFFER_SAMPLES, chunk, sizeof(chunk), 160, &is_overflow) == -1);
	assert(is_overflow == 1);
	assert(pending == G729_BUFFER_SAMPLES);
	assert(g729_core_append_slin(buf, &pending, G729_BUFFER_SAMPLES, chunk, sizeof(chunk), 160) == -1);
	assert(pending == G729_BUFFER_SAMPLES);

	/* Empty no-op frame with NULL pointer is safe */
	pending = 0;
	assert(g729_core_append_slin_checked(buf, &pending, G729_BUFFER_SAMPLES, NULL, 0, 0, &is_overflow) == 0);
	assert(is_overflow == 0);

	/* Mismatched byte/sample count, negative lengths, NULL pointer rejected with is_overflow=0 */
	assert(g729_core_append_slin_checked(buf, &pending, G729_BUFFER_SAMPLES, NULL, 160, 80, &is_overflow) == -1);
	assert(is_overflow == 0);
	assert(g729_core_append_slin_checked(buf, &pending, G729_BUFFER_SAMPLES, chunk, 100, 80, &is_overflow) == -1);
	assert(is_overflow == 0);
	assert(g729_core_append_slin_checked(buf, &pending, G729_BUFFER_SAMPLES, chunk, -2, -1, &is_overflow) == -1);
	assert(is_overflow == 0);
	assert(pending == 0);
}

static void test_encoder_output_buffer_bound_and_unaligned_memmove(void)
{
	bcg729EncoderChannelContextStruct *enc = initBcg729EncoderChannel(0);
	bcg729EncoderChannelContextStruct *enc_ref = initBcg729EncoderChannel(0);
	int16_t buf[320];
	uint8_t small_out[20]; /* Room for only 2 G.729 frames (20 bytes) */
	int pending = 320;     /* 4 frames pending */
	int out_bytes = 0;
	int consumed = 0;

	assert(enc != NULL && enc_ref != NULL);
	fill_sine_8k(buf, 320, 600.0, 9000.0);

	/* Buffer too small for even 1 frame (< 10 bytes) returns 0 without consuming */
	assert(g729_core_encode_buffered(enc, buf, &pending, small_out, 9, &out_bytes, &consumed) == 0);
	assert(out_bytes == 0 && consumed == 0 && pending == 320);

	/* Invalid arguments rejected */
	assert(g729_core_encode_buffered(NULL, buf, &pending, small_out, 20, &out_bytes, &consumed) == -1);
	assert(g729_core_encode_buffered(enc, buf, &pending, small_out, -1, &out_bytes, &consumed) == -1);

	/* First call encodes only 2 frames into 20-byte buffer and shifts remainder */
	assert(g729_core_encode_buffered(enc, buf, &pending, small_out, sizeof(small_out), &out_bytes, &consumed) == 2);
	assert(out_bytes == 20 && consumed == 160 && pending == 160);

	/* Second call drains remaining 2 frames */
	assert(g729_core_encode_buffered(enc, buf, &pending, small_out, sizeof(small_out), &out_bytes, &consumed) == 2);
	assert(out_bytes == 20 && consumed == 160 && pending == 0);

	closeBcg729EncoderChannel(enc);

	/* Unaligned PCM chunking (50 + 50 + 60 = 160 samples) must match contiguous 160-sample encode bit-exact */
	enc = initBcg729EncoderChannel(0);
	{
		int16_t src[160];
		int16_t acc_buf[256];
		uint8_t chunked_wire[20];
		uint8_t ref_wire[20];
		int acc_pending = 0;
		int total_wire = 0;
		int ref_pending = 160;
		int16_t ref_buf[160];

		fill_sine_8k(src, 160, 750.0, 11000.0);
		memcpy(ref_buf, src, sizeof(src));

		/* Chunk 1: 50 samples (< 80, encodes 0 frames) */
		assert(g729_core_append_slin(acc_buf, &acc_pending, 256, src, 50 * 2, 50) == 0);
		assert(g729_core_encode_buffered(enc, acc_buf, &acc_pending, chunked_wire + total_wire, 20 - total_wire, &out_bytes, &consumed) == 0);
		assert(acc_pending == 50 && out_bytes == 0 && consumed == 0);

		/* Chunk 2: +50 = 100 samples (encodes 1 frame, memmoves 20 tail samples) */
		assert(g729_core_append_slin(acc_buf, &acc_pending, 256, src + 50, 50 * 2, 50) == 0);
		assert(g729_core_encode_buffered(enc, acc_buf, &acc_pending, chunked_wire + total_wire, 20 - total_wire, &out_bytes, &consumed) == 1);
		assert(acc_pending == 20 && out_bytes == 10 && consumed == 80);
		total_wire += out_bytes;

		/* Chunk 3: +60 = 80 samples (encodes 2nd frame, drains cleanly to 0) */
		assert(g729_core_append_slin(acc_buf, &acc_pending, 256, src + 100, 60 * 2, 60) == 0);
		assert(g729_core_encode_buffered(enc, acc_buf, &acc_pending, chunked_wire + total_wire, 20 - total_wire, &out_bytes, &consumed) == 1);
		assert(acc_pending == 0 && out_bytes == 10 && consumed == 80);
		total_wire += out_bytes;
		assert(total_wire == 20);

		assert(g729_core_encode_buffered(enc_ref, ref_buf, &ref_pending, ref_wire, 20, &out_bytes, &consumed) == 2);
		assert(out_bytes == 20 && memcmp(chunked_wire, ref_wire, 20) == 0);
	}

	closeBcg729EncoderChannel(enc);
	closeBcg729EncoderChannel(enc_ref);
}

static void test_legacy_ptimes_and_sid_framing(void)
{
	/* Verify legacy SIP phone/trunk ptimes: 10/20/30/40/60 ms active frames,
	 * standalone 2B SID, and 12B/22B/32B (speech + trailing Annex B SID).
	 */
	const int ptime_frames[] = { 1, 2, 3, 4, 6 };
	size_t p;

	for (p = 0; p < sizeof(ptime_frames) / sizeof(ptime_frames[0]); p++) {
		int nf = ptime_frames[p];
		int nsamp = nf * G729_SAMPLES;
		bcg729EncoderChannelContextStruct *enc = initBcg729EncoderChannel(0);
		bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
		int16_t pcm_in[6 * G729_SAMPLES];
		int16_t pcm_out[7 * G729_SAMPLES];
		uint8_t wire[6 * G729_FRAME_LEN + G729_SID_LEN];
		int64_t total_energy = 0;
		int pkt_idx;
		struct g729_decode_result dres;

		/* Send 4 consecutive packets at this ptime (clears 5 ms lookahead) */
		for (pkt_idx = 0; pkt_idx < 4; pkt_idx++) {
			int pending = nsamp;
			int out_bytes = 0, consumed = 0;
			int i;
			for (i = 0; i < nsamp; i++) {
				int n = pkt_idx * nsamp + i;
				pcm_in[i] = (int16_t)(11000.0 * sin(2.0 * 3.14159265358979323846 * 800.0 * (double)n / 8000.0));
			}
			assert(g729_core_encode_buffered(enc, pcm_in, &pending, wire, sizeof(wire), &out_bytes, &consumed) == nf);
			assert(out_bytes == nf * G729_FRAME_LEN && consumed == nsamp && pending == 0);

			/* Pure active speech packet */
			assert(g729_core_decode_frame(dec, wire, out_bytes, nsamp, pcm_out, 0, nsamp, &dres) == 0);
			assert(dres.speech_frames == nf && dres.sid_frames == 0 && dres.plc_frames == 0);
			assert(dres.malformed == 0 && dres.overflow == 0 && dres.samples_written == nsamp);
			total_energy += pcm_energy(pcm_out, nsamp);
		}
		assert(total_energy > 1000000LL);

		/* Active speech + trailing 2B Annex B SID (12B/22B/32B/42B/62B) */
		wire[nf * G729_FRAME_LEN] = 0x6a;
		wire[nf * G729_FRAME_LEN + 1] = 0x3c;
		assert(g729_core_decode_frame(dec, wire, nf * G729_FRAME_LEN + G729_SID_LEN, nsamp + G729_SAMPLES, pcm_out, 0, nsamp + G729_SAMPLES, &dres) == 0);
		assert(dres.speech_frames == nf && dres.sid_frames == 1 && dres.plc_frames == 0);
		assert(dres.malformed == 0 && dres.samples_written == nsamp + G729_SAMPLES);

		closeBcg729EncoderChannel(enc);
		closeBcg729DecoderChannel(dec);
	}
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

	/* Valid 10-byte speech + 2-byte Annex B SID (12 bytes) and NULL res */
	{
		uint8_t *pkt12 = malloc(12);
		assert(pkt12 != NULL);
		memcpy(pkt12, ex_g729, 10);
		pkt12[10] = 0x24;
		pkt12[11] = 0x1e;
		assert(g729_core_decode_frame(dec, pkt12, 12, 160, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == 0);
		assert(dres.speech_frames == 1 && dres.sid_frames == 1 && dres.malformed == 0 && dres.samples_written == 160);
		assert(g729_core_decode_frame(dec, pkt12, 12, 160, out_pcm, 0, G729_BUFFER_SAMPLES, NULL) == 0);
		free(pkt12);
	}

	/* Negative length, NULL non-empty payload, invalid cur/max rejected */
	assert(g729_core_decode_frame(dec, ex_g729, -1, 80, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == -1);
	assert(dres.malformed == 1);
	assert(g729_core_decode_frame(dec, NULL, 10, 80, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == -1);
	assert(dres.malformed == 1);
	assert(g729_core_decode_frame(dec, ex_g729, 10, 80, out_pcm, -1, 80, &dres) == -1);
	assert(g729_core_decode_frame(dec, ex_g729, 10, 80, out_pcm, 81, 80, &dres) == -1);

	closeBcg729DecoderChannel(dec);
}

static void test_atomic_decoder_and_plc_overflow(void)
{
	/* Verify overflow fails atomically: returns -1, res.overflow=1,
	 * res.samples_written=0, ZERO dst[] writes, and ZERO decoder state mutation.
	 */
	bcg729DecoderChannelContextStruct *dec_a = initBcg729DecoderChannel();
	bcg729DecoderChannelContextStruct *dec_b = initBcg729DecoderChannel();
	int16_t dst[320];
	int16_t sentinel[320];
	int16_t next_a[80], next_b[80];
	uint8_t pkt30[30];
	uint8_t pkt22[22];
	struct g729_decode_result dres;
	int i;

	for (i = 0; i < 3; i++) {
		memcpy(pkt30 + i * 10, ex_g729, 10);
	}
	memcpy(pkt22, ex_g729, 10);
	memcpy(pkt22 + 10, ex_g729, 10);
	pkt22[20] = 0x6a;
	pkt22[21] = 0x3c;

	/* Warm both decoders identically */
	for (i = 0; i < 5; i++) {
		assert(g729_core_decode_frame(dec_a, ex_g729, 10, 80, dst, 0, 80, &dres) == 0);
		assert(g729_core_decode_frame(dec_b, ex_g729, 10, 80, dst, 0, 80, &dres) == 0);
	}

	memset(sentinel, 0x5a, sizeof(sentinel));
	memcpy(dst, sentinel, sizeof(dst));

	/* Mid-packet overflow: 30B (240 samples) into 160-sample remaining capacity */
	assert(g729_core_decode_frame(dec_a, pkt30, 30, 240, dst, 160, 320, &dres) == -1);
	assert(dres.overflow == 1 && dres.samples_written == 0 && dres.speech_frames == 0);
	assert(memcmp(dst, sentinel, sizeof(dst)) == 0);

	/* Speech + SID overflow: 22B (240 samples) into 160-sample remaining capacity */
	assert(g729_core_decode_frame(dec_a, pkt22, 22, 240, dst, 160, 320, &dres) == -1);
	assert(dres.overflow == 1 && dres.samples_written == 0);
	assert(memcmp(dst, sentinel, sizeof(dst)) == 0);

	/* Huge src_len (INT_MAX) must not integer-overflow capacity check */
	assert(g729_core_decode_frame(dec_a, pkt30, INT_MAX, 80, dst, 0, 320, &dres) == -1);
	assert(dres.overflow == 1 && dres.samples_written == 0);
	assert(memcmp(dst, sentinel, sizeof(dst)) == 0);

	/* PLC overflow: requested_samples=240 (3 frames) into 160-sample remaining space */
	assert(g729_core_decode_frame(dec_a, NULL, 0, 240, dst, 160, 320, &dres) == -1);
	assert(dres.overflow == 1 && dres.samples_written == 0 && dres.plc_frames == 0);
	assert(memcmp(dst, sentinel, sizeof(dst)) == 0);

	/* Confirm dec_a internal DSP state is still bit-exact identical to untouched dec_b */
	assert(g729_core_decode_frame(dec_a, ex_g729, 10, 80, next_a, 0, 80, &dres) == 0);
	assert(g729_core_decode_frame(dec_b, ex_g729, 10, 80, next_b, 0, 80, &dres) == 0);
	assert(memcmp(next_a, next_b, sizeof(next_a)) == 0);

	closeBcg729DecoderChannel(dec_a);
	closeBcg729DecoderChannel(dec_b);
}

static void test_plc_and_annex_b_cng_continuity(void)
{
	bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
	bcg729DecoderChannelContextStruct *dec_ref = initBcg729DecoderChannel();
	int16_t out_pcm[1600];
	int16_t ref_pcm[80];
	struct g729_decode_result dres;
	uint8_t sid[2] = { 0x6a, 0x3c }; /* Non-zero comfort noise level (gain index 30/2=15 -> 401) */
	int64_t e_first, e_last, e_cng = 0;
	int i;

	/* First-frame erasure on brand-new decoder must output exact silence */
	assert(g729_core_decode_frame(dec, NULL, 0, 80, out_pcm, 0, 1600, &dres) == 0);
	assert(dres.plc_frames == 1 && dres.samples_written == 80);
	assert(pcm_energy(out_pcm, 80) == 0);

	/* Active frame -> 20 ms lost packet (requested_samples=160 -> 2 PLC frames) */
	for (i = 0; i < 5; i++) {
		assert(g729_core_decode_frame(dec, ex_g729, 10, 80, out_pcm, 0, 1600, &dres) == 0);
		assert(dres.speech_frames == 1);
	}

	assert(g729_core_decode_frame(dec, NULL, 0, 160, out_pcm, 80, 1600, &dres) == 0);
	assert(dres.plc_frames == 2 && dres.samples_written == 160);
	e_first = pcm_energy(out_pcm + 80, 80);
	assert(e_first > 0);

	/* 100 consecutive erasures (10 capped calls of 10 frames) decay cleanly toward silence */
	for (i = 0; i < 10; i++) {
		assert(g729_core_decode_frame(dec, NULL, 0, 999999, out_pcm, 0, 1600, &dres) == 0);
		assert(dres.plc_frames == G729_MAX_PLC_FRAMES);
		assert(dres.samples_written == G729_MAX_PLC_FRAMES * G729_SAMPLES);
	}
	e_last = pcm_energy(out_pcm + (G729_MAX_PLC_FRAMES - 1) * G729_SAMPLES, G729_SAMPLES);
	assert(e_last < e_first / 100);

	/* Annex B SID frame followed by untransmitted DTX silence (datalen=0, bitStream=NULL):
	 * Verify comfort noise stays non-zero (not overwritten by zeroed SID) AND is
	 * bit-exact identical to calling bcg729Decoder(NULL, 0, frameErasure=0, SID=1, 0).
	 */
	closeBcg729DecoderChannel(dec);
	dec = initBcg729DecoderChannel();
	assert(g729_core_decode_frame(dec, sid, 2, 80, out_pcm, 0, 1600, &dres) == 0);
	assert(dres.sid_frames == 1);
	bcg729Decoder(dec_ref, sid, 2, 0, 1, 0, ref_pcm);
	assert(memcmp(out_pcm, ref_pcm, sizeof(ref_pcm)) == 0);

	for (i = 0; i < 20; i++) {
		assert(g729_core_decode_frame(dec, NULL, 0, 80, out_pcm, 0, 1600, &dres) == 0);
		assert(dres.plc_frames == 1 && dres.samples_written == 80);
		bcg729Decoder(dec_ref, NULL, 0, 0, 1, 0, ref_pcm);
		assert(memcmp(out_pcm, ref_pcm, sizeof(ref_pcm)) == 0);
		e_cng += pcm_energy(out_pcm, 80);
	}
	assert(e_cng > 10000LL);

	/* SID -> Active speech recovery produces clean active audio */
	for (i = 0; i < 5; i++) {
		assert(g729_core_decode_frame(dec, ex_g729, 10, 80, out_pcm, 0, 1600, &dres) == 0);
		assert(dres.speech_frames == 1);
	}
	assert(pcm_energy(out_pcm, 80) > 10000LL);

	/* Decoder output buffer overflow protection */
	assert(g729_core_decode_frame(dec, ex_g729, 10, 80, out_pcm, 1560, 1600, &dres) == -1);
	assert(dres.overflow == 1);

	closeBcg729DecoderChannel(dec);
	closeBcg729DecoderChannel(dec_ref);
}

static void test_lost_run_cap(void)
{
	int run = 0;
	int concealed = 0;
	int i;

	/* A sequence number jump reports thousands of lost packets at once */
	for (i = 1; i <= 32767; i++) {
		concealed += !g729_core_skip_lost(&run, 0, i);
	}
	assert(concealed == G729_MAX_LOST_RUN);

	/* A negative length must never reset lost_run or silently skip */
	assert(g729_core_skip_lost(&run, -1, 32768) == 0);
	assert(run == G729_MAX_LOST_RUN);

	/* The next received packet ends the run */
	assert(g729_core_skip_lost(&run, 20, 32768) == 0);
	assert(run == 0);
	assert(g729_core_skip_lost(&run, 0, 32769) == 0);

	/* Jitter buffer interpolation (no sequence number) is never capped */
	for (i = 0; i < 1000; i++) {
		assert(g729_core_skip_lost(&run, 0, 0) == 0);
	}
}

static void test_active_to_sid_cng_spike_regression(void)
{
	/* Regression for Bcg729 SUB64 32-bit truncation, Ea overflow, missing Ei reset,
	 * and missing SATURATE in cng.c when transitioning from loud speech to quiet SID.
	 */
	uint64_t rng = 0x123456789abcdef0ULL;
	word16_t exc[L_PAST_EXCITATION + L_FRAME];
	int max_exc = 0;
	int trial, i;

	for (trial = 0; trial < 200; trial++) {
		uint16_t seed = (uint16_t)(11111 + trial);
		for (i = 0; i < L_PAST_EXCITATION; i++) {
			exc[i] = (word16_t)(((int32_t)(fuzz_rng_next(&rng) % 30001)) - 15000);
		}
		memset(exc + L_PAST_EXCITATION, 0, L_FRAME * sizeof(word16_t));
		computeComfortNoiseExcitationVector(2 /* SIDGainCodebook[0] = 0.25 in Q3 */, &seed, exc + L_PAST_EXCITATION, NULL, NULL);
		for (i = 0; i < L_FRAME; i++) {
			int a = exc[L_PAST_EXCITATION + i] < 0 ? -(int)exc[L_PAST_EXCITATION + i] : (int)exc[L_PAST_EXCITATION + i];
			if (a > max_exc) {
				max_exc = a;
			}
		}
	}
	assert(max_exc <= 5);

	/* End-to-end loud max-gain 10B active speech -> quiet 2B SID -> CNG decay */
	{
		bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
		uint16_t p[NB_PARAMETERS] = { 0 };
		uint8_t loud[10];
		uint8_t quiet_sid[2] = { 0x20, 0x00 }; /* gain index 0 -> SIDGainCodebook[0] = 2 */
		int16_t out[80];
		int epk = 0;

		p[1] = 50; p[2] = 10; p[3] = 10;
		p[4] = 60; p[5] = computeParity(60);
		p[6] = 0x1234; p[7] = 0x0f;
		p[8] = indexMappingGA[7]; p[9] = indexMappingGB[15];
		p[10] = 17; p[11] = 0x0567; p[12] = 0x05;
		p[13] = indexMappingGA[7]; p[14] = indexMappingGB[15];
		parametersArray2BitStream(p, loud);

		for (i = 0; i < 10; i++) {
			bcg729Decoder(dec, loud, 10, 0, 0, 0, out);
		}
		bcg729Decoder(dec, quiet_sid, 2, 0, 1, 0, out);
		/* Check newly synthesized SID frame excitation (shifted to [L_PAST_EXCITATION-80..L_PAST_EXCITATION-1]) */
		for (i = L_PAST_EXCITATION - 80; i < L_PAST_EXCITATION; i++) {
			int a = dec->excitationVector[i] < 0 ? -(int)dec->excitationVector[i] : (int)dec->excitationVector[i];
			if (a > epk) {
				epk = a;
			}
		}
		assert(epk <= 5);

		for (i = 0; i < 4; i++) {
			bcg729Decoder(dec, NULL, 0, 1, 0, 0, out);
		}
		assert(pcm_peak(out, 80) < 50);
		closeBcg729DecoderChannel(dec);
	}
}

static void test_bcg729_dsp_regressions(void)
{
	/* 1. countLeadingZeros & unsignedCountLeadingZeros must never loop on <= 0 */
	assert(countLeadingZeros(0) == 31);
	assert(countLeadingZeros(1) == 30);
	assert(countLeadingZeros(0x40000000) == 0);
	assert(countLeadingZeros(0x7fffffff) == 0);
	assert(countLeadingZeros(-1) == 0);
	assert(countLeadingZeros(-2) == 0);
	assert(countLeadingZeros((word32_t)MININT32) == 0);
	assert(countLeadingZeros((word32_t)0xC0000000U) == 0);
	assert(unsignedCountLeadingZeros(0) == 32);
	assert(unsignedCountLeadingZeros(1) == 31);
	assert(unsignedCountLeadingZeros(0x80000000U) == 0);

	/* 2. g729Asin_Q15Q13(-32768) / g729Acos_Q15Q13(-32768) / g729Log2_Q0Q16(<=0) no SIGFPE */
	assert(g729Asin_Q15Q13((word16_t)-32768) == -HALF_PI_Q13);
	assert(g729Acos_Q15Q13((word16_t)-32768) == 2 * HALF_PI_Q13);
	assert(g729Log2_Q0Q16(0) == 0);
	assert(g729Log2_Q0Q16(-1) == 0);
	assert(g729Log2_Q0Q16((word32_t)MININT32) == 0);
	assert(g729Atan_Q15Q13((word32_t)MININT32) == -HALF_PI_Q13);

	/* 3. fixedCodebookSearch PhiScaling uint16 underflow regression (L=(0,1,2,2), T=32, beta=19000) */
	{
		static const word16_t ge[NB_LSP_COEFF] = {
			GAMMA_E1, GAMMA_E2, GAMMA_E3, GAMMA_E4, GAMMA_E5,
			GAMMA_E6, GAMMA_E7, GAMMA_E8, GAMMA_E9, GAMMA_E10
		};
		bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
		uint16_t L[4] = { 0, 1, 2, 2 };
		word16_t qLSP[NB_LSP_COEFF], LP[NB_LSP_COEFF], wLP[NB_LSP_COEFF];
		word16_t impIn[L_SUBFRAME] = { 0 };
		word16_t hbuf[NB_LSP_COEFF + L_SUBFRAME];
		word16_t target[L_SUBFRAME] = { 0 };
		word16_t filt[L_SUBFRAME] = { 0 };
		word16_t fcv[L_SUBFRAME], fcvc[L_SUBFRAME];
		uint16_t fcp = 0, fcps = 0;
		int k;

		for (k = 0; k < 6; k++) {
			decodeLSP(dec, L, qLSP, 0);
		}
		closeBcg729DecoderChannel(dec);
		qLSP2LP(qLSP, LP);
		for (k = 0; k < NB_LSP_COEFF; k++) {
			wLP[k] = MULT16_16_P15(LP[k], ge[k]);
		}
		impIn[0] = ONE_IN_Q12;
		memset(hbuf, 0, sizeof(hbuf));
		synthesisFilter(impIn, wLP, hbuf + NB_LSP_COEFF);
		fixedCodebookSearch(target, hbuf + NB_LSP_COEFF, 32, 19000, filt, 0, &fcp, &fcps, fcv, fcvc);
	}

	/* 4. VAD=1 MAXINT32+1 real-PCM hang regression + singular autoCorrelation2LP */
	{
		bcg729EncoderChannelContextStruct *enc = initBcg729EncoderChannel(1);
		int16_t pcm[80], f3[80];
		uint8_t out[10], len = 0;
		word32_t ac[NB_LSP_COEFF + 1], rc[NB_LSP_COEFF], resE = -1;
		word16_t lp[NB_LSP_COEFF];
		int f, i;

		for (f = 0; f < 3; f++) {
			for (i = 0; i < 80; i++) {
				pcm[i] = (int16_t)(((i % 4) < 2) ? 19100 : -19100);
			}
			bcg729Encoder(enc, pcm, out, &len);
		}
		for (i = 0; i < 80; i++) {
			f3[i] = (int16_t)(((i % 4) < 2) ? 19100 : -19100);
		}
		f3[39] = -19550;
		f3[76] = 19277;
		f3[79] = -30693;
		bcg729Encoder(enc, f3, out, &len);
		assert(len == 0 || len == 2 || len == 10);
		closeBcg729EncoderChannel(enc);

		for (i = 0; i < NB_LSP_COEFF + 1; i++) {
			ac[i] = 0x40000000;
		}
		autoCorrelation2LP(ac, lp, rc, &resE);
		assert(resE >= 0);
		memset(ac, 0, sizeof(ac));
		autoCorrelation2LP(ac, lp, rc, &resE);
		assert(resE == 0);
	}

	/* 5. VAD=1 speech -> silence -> SID -> DTX -> speech end-to-end roundtrip +
	 * LP2LSPConversion zero-division & INT16_MIN (-32768) regression.
	 */
	{
		bcg729EncoderChannelContextStruct *enc = initBcg729EncoderChannel(1);
		bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
		int16_t pcm[80], out_pcm[80];
		uint8_t wire[10], len = 0;
		struct g729_decode_result dres;
		int saw_speech = 0, saw_sid = 0, saw_dtx = 0;
		int k, i;

		for (k = 0; k < 400; k++) {
			for (i = 0; i < 80; i++) {
				if (k < 60 || (k >= 160 && k < 210)) {
					double s = 12000.0 * sin(2.0 * 3.14159265358979323846 * 440.0 * (double)(k * 80 + i) / 8000.0)
					         + 4000.0 * sin(2.0 * 3.14159265358979323846 * 1200.0 * (double)(k * 80 + i) / 8000.0);
					pcm[i] = (int16_t)s;
				} else if (k < 160) {
					pcm[i] = (int16_t)((i % 5) - 2);
				} else if (k < 250) {
					pcm[i] = 0;
				} else if (k < 290) {
					pcm[i] = 32767;
				} else if (k < 330) {
					pcm[i] = -32768;
				} else if (k < 365) {
					pcm[i] = (i % 2) ? 32767 : -32768;
				} else {
					pcm[i] = (int16_t)((i == (k % 80)) ? -32768 : 0);
				}
			}
			bcg729Encoder(enc, pcm, wire, &len);
			assert(len == 0 || len == 2 || len == 10);
			if (len == 10) {
				saw_speech++;
			} else if (len == 2) {
				saw_sid++;
			} else {
				saw_dtx++;
			}
			assert(g729_core_decode_frame(dec, len ? wire : NULL, len, 80, out_pcm, 0, 80, &dres) == 0);
		}
		assert(saw_speech > 0 && saw_sid > 0 && saw_dtx > 0);
		closeBcg729EncoderChannel(enc);
		closeBcg729DecoderChannel(dec);
	}
}

static void test_adversarial_fuzz(void)
{
	uint64_t rng = 0x9e3779b97f4a7c15ULL;
	bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
	bcg729EncoderChannelContextStruct *enc0 = initBcg729EncoderChannel(0);
	bcg729EncoderChannelContextStruct *enc1 = initBcg729EncoderChannel(1);
	int16_t out_pcm[G729_BUFFER_SAMPLES];
	struct g729_decode_result dres;
	int i, j;

	/* 1. Targeted pitch boundary P1=255 (valid parity), P2=31 -> intPitchDelay=144 -> erasure/parity/SID */
	{
		uint16_t p[NB_PARAMETERS] = { 0 };
		uint8_t f144[10], fpar[10];
		uint8_t sid[2] = { 0x6a, 0x3c };
		p[4] = 255;
		p[5] = computeParity(255);
		p[10] = 31;
		parametersArray2BitStream(p, f144);
		p[5] ^= 1;
		parametersArray2BitStream(p, fpar);

		assert(g729_core_decode_frame(dec, f144, 10, 80, out_pcm, 0, 80, &dres) == 0);
		assert(dec->previousIntPitchDelay == 144);
		assert(g729_core_decode_frame(dec, NULL, 0, 80, out_pcm, 0, 80, &dres) == 0);
		assert(g729_core_decode_frame(dec, f144, 10, 80, out_pcm, 0, 80, &dres) == 0);
		assert(g729_core_decode_frame(dec, fpar, 10, 80, out_pcm, 0, 80, &dres) == 0);
		assert(g729_core_decode_frame(dec, f144, 10, 80, out_pcm, 0, 80, &dres) == 0);
		assert(g729_core_decode_frame(dec, sid, 2, 80, out_pcm, 0, 80, &dres) == 0);
	}

	/* 2. Sweep all 32 SIDGainCodebook levels + 512 distinct 2B SID bit patterns */
	for (i = 0; i < 512; i++) {
		uint8_t sid[2];
		sid[0] = (uint8_t)((i * 37) & 0xff);
		sid[1] = (uint8_t)(((i & 0x1f) << 1) | ((i & 0x60) << 1));
		assert(g729_core_decode_frame(dec, sid, 2, 80, out_pcm, 0, 80, &dres) == 0);
		assert(dres.sid_frames == 1);
		assert(g729_core_decode_frame(dec, NULL, 0, 80, out_pcm, 0, 80, &dres) == 0);
	}

	/* 3. 20,000 deterministic pseudorandom 10B / 2B / 12B / 20B / 22B / PLC / malformed packets */
	for (i = 0; i < 20000; i++) {
		uint64_t r1 = fuzz_rng_next(&rng);
		uint64_t r2 = fuzz_rng_next(&rng);
		uint64_t r3 = fuzz_rng_next(&rng);
		uint8_t pkt[32];
		int mode = (int)(r1 & 15);

		memcpy(pkt, &r1, 8);
		memcpy(pkt + 8, &r2, 8);
		memcpy(pkt + 16, &r3, 8);
		memcpy(pkt + 24, &r1, 8);

		if (mode == 0) {
			assert(g729_core_decode_frame(dec, NULL, 0, 80 * (1 + (int)((r2 >> 4) % 4)), out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == 0);
		} else if (mode == 1) {
			assert(g729_core_decode_frame(dec, pkt, 2, 80, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == 0);
		} else if (mode == 2) {
			assert(g729_core_decode_frame(dec, pkt, 12, 160, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == 0);
			assert(dres.speech_frames == 1 && dres.sid_frames == 1);
		} else if (mode == 3) {
			assert(g729_core_decode_frame(dec, pkt, 22, 240, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == 0);
			assert(dres.speech_frames == 2 && dres.sid_frames == 1);
		} else if (mode == 4) {
			int bad_len = 1 + (int)((r2 >> 8) % 15);
			assert(g729_core_decode_frame(dec, pkt, bad_len, 80, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == 0);
		} else {
			int len = (mode == 5) ? 20 : 10;
			assert(g729_core_decode_frame(dec, pkt, len, len * 8, out_pcm, 0, G729_BUFFER_SAMPLES, &dres) == 0);
		}
	}

	/* 4. 2,000 adversarial PCM frames through encoder (both VAD=0 and VAD=1) */
	for (i = 0; i < 2000; i++) {
		int16_t pcm[80];
		uint8_t wire[10], len = 0;
		int mode = (i / 15) % 10;
		for (j = 0; j < 80; j++) {
			uint64_t r = fuzz_rng_next(&rng);
			switch (mode) {
			case 0: pcm[j] = 0; break;
			case 1: pcm[j] = 32767; break;
			case 2: pcm[j] = -32768; break;
			case 3: pcm[j] = (j & 1) ? 32767 : -32768; break;
			case 4: pcm[j] = (int16_t)r; break;
			case 5: pcm[j] = (j == (i % 80)) ? -32768 : 0; break;
			case 6: pcm[j] = (r & 1) ? 32767 : -32768; break;
			case 7: pcm[j] = (int16_t)(((j % 4) < 2) ? 32767 : -32768); break;
			case 8: pcm[j] = (int16_t)(28000.0 * sin(2.0 * 3.14159265358979323846 * (200.0 + (double)(i % 3400)) * (double)j / 8000.0)); break;
			default: pcm[j] = (int16_t)((r % 9) - 4); break;
			}
		}
		bcg729Encoder(enc0, pcm, wire, &len);
		assert(len == 10);
		bcg729Encoder(enc1, pcm, wire, &len);
		assert(len == 0 || len == 2 || len == 10);
	}

	closeBcg729DecoderChannel(dec);
	closeBcg729EncoderChannel(enc0);
	closeBcg729EncoderChannel(enc1);
}

static void test_steady_tone_taming_and_lp_overflow(void)
{
	/* Verify ITU-T G.729 §4.1.6 LP synthesis overflow recovery and §3.9.2/3.9.3
	 * encoder taming prevent decoder lock-up on steady PBX tones (425/700/800 Hz).
	 */
	static const double tone_freqs[] = { 425.0, 700.0, 800.0 };
	static const double lead_freqs[] = { 3300.0, 2100.0, 1400.0 };
	const double pi = 3.14159265358979323846;
	const double target_dbfs = -12.0;
	const double amp = 32767.0 * pow(10.0, target_dbfs / 20.0);
	size_t c;

	for (c = 0; c < sizeof(tone_freqs) / sizeof(tone_freqs[0]); c++) {
		bcg729EncoderChannelContextStruct *enc = initBcg729EncoderChannel(0);
		bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
		int16_t in_pcm[80];
		int16_t out_pcm[80];
		uint8_t wire[10];
		uint8_t len = 0;
		double real = 0.0, imag = 0.0;
		int clipped = 0;
		int frame, i;

		assert(enc != NULL && dec != NULL);

		/* 1 second high-frequency lead-in (100 frames) */
		for (frame = 0; frame < 100; frame++) {
			for (i = 0; i < 80; i++) {
				int idx = frame * 80 + i;
				in_pcm[i] = (int16_t)lrint(amp * sin(2.0 * pi * lead_freqs[c] * (double)idx / 8000.0));
			}
			bcg729Encoder(enc, in_pcm, wire, &len);
			assert(len == 10);
			bcg729Decoder(dec, wire, len, 0, 0, 0, out_pcm);
		}

		/* 3 seconds steady target tone (300 frames); measure last 1 second */
		for (frame = 0; frame < 300; frame++) {
			for (i = 0; i < 80; i++) {
				int idx = frame * 80 + i;
				in_pcm[i] = (int16_t)lrint(amp * sin(2.0 * pi * tone_freqs[c] * (double)idx / 8000.0));
			}
			bcg729Encoder(enc, in_pcm, wire, &len);
			assert(len == 10);
			bcg729Decoder(dec, wire, len, 0, 0, 0, out_pcm);
			if (frame >= 200) {
				for (i = 0; i < 80; i++) {
					int idx = (frame - 200) * 80 + i;
					double angle = 2.0 * pi * tone_freqs[c] * (double)idx / 8000.0;
					real += (double)out_pcm[i] * cos(angle);
					imag -= (double)out_pcm[i] * sin(angle);
					if (out_pcm[i] >= 32767 || out_pcm[i] <= -32768) {
						clipped++;
					}
				}
			}
		}

		{
			double level = 20.0 * log10(sqrt(real * real + imag * imag) * 2.0 / 8000.0 / 32767.0 + 1e-12);
			assert(fabs(level - target_dbfs) < 2.0);
			assert(clipped == 0);
		}

		closeBcg729EncoderChannel(enc);
		closeBcg729DecoderChannel(dec);
	}
}

static void test_qlsp2lp_saturation_and_postfilter_rh0_safety(void)
{
	/* Sweep repeated 10-byte frames across all 128 L1 codebook indices and extreme
	 * L2/L3 combinations that previously wrapped qLSP2LP int16_t LP coefficients and
	 * overflowed 32-bit rh0 in postFilter (SIGFPE division-by-zero risk).
	 */
	bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
	int16_t out_pcm[80];
	unsigned int l1, l2;
	assert(dec != NULL);

	for (l1 = 0; l1 < 128; l1++) {
		for (l2 = 0; l2 < 32; l2++) {
			uint8_t frame[10];
			int rep;
			/* Pack L0=1, L1=l1 (7 bits), L2=l2 (5 bits), L3=l2 (5 bits), max excitation bits */
			frame[0] = (uint8_t)(0x80u | (l1 & 0x7fu));
			frame[1] = (uint8_t)(((l2 & 0x1fu) << 3) | ((l2 >> 2) & 0x07u));
			frame[2] = (uint8_t)(((l2 & 0x03u) << 6) | 0x3fu);
			memset(frame + 3, 0xff, 7);
			for (rep = 0; rep < 4; rep++) {
				bcg729Decoder(dec, frame, 10, 0, 0, 0, out_pcm);
			}
		}
	}

	/* Defense-in-depth: 0-byte RFC3389 SID and erasure+SID with non-NULL bitstream must not crash/UB */
	{
		uint8_t dummy[2] = { 0x10, 0x20 };
		bcg729Decoder(dec, dummy, 0, 0, 1, 1, out_pcm);
		bcg729Decoder(dec, dummy, 2, 1, 1, 0, out_pcm);
	}

	closeBcg729DecoderChannel(dec);
}

int main(void)
{
	test_roundtrip_speech();
	test_encoder_overflow_and_validation();
	test_encoder_output_buffer_bound_and_unaligned_memmove();
	test_legacy_ptimes_and_sid_framing();
	test_decoder_malformed_and_truncated_packets();
	test_atomic_decoder_and_plc_overflow();
	test_plc_and_annex_b_cng_continuity();
	test_lost_run_cap();
	test_active_to_sid_cng_spike_regression();
	test_bcg729_dsp_regressions();
	test_adversarial_fuzz();
	test_steady_tone_taming_and_lp_overflow();
	test_qlsp2lp_saturation_and_postfilter_rh0_safety();
	printf("All G.729 core, Bcg729 1.1.2 regression, interop & fuzz tests passed.\n");
	return 0;
}
