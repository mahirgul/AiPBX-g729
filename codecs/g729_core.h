/*
 * Pure G.729A/B framing, PLC, and buffer-bounded encode/decode helpers.
 *
 * Derived from arkadijs/asterisk-g72x (Arkadi Shishlov and contributors).
 * Modified 2026 by Mahir Gul and AiPBX Contributors: extracted Asterisk-free
 * framing helpers with atomic overflow checks, RFC 3551 section 4.5.6 SID
 * parsing, and strict bounds validation for ASan/UBSan testing.
 *
 * SPDX-FileCopyrightText: Arkadi Shishlov <arkadi.shishlov@gmail.com> and contributors
 * SPDX-FileCopyrightText: 2026 Mahir Gul and AiPBX Contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef AIPBX_G729_CORE_H
#define AIPBX_G729_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "bcg729/decoder.h"
#include "bcg729/encoder.h"

#define G729_FRAME_LEN      10    /* 10 ms active G.729A speech frame (bytes) */
#define G729_SID_LEN        2     /* 10 ms G.729B SID frame (bytes) */
#define G729_SAMPLES        80    /* 10 ms at 8000 Hz */
#define G729_SLIN_FRAME_LEN 160   /* 80 int16_t samples = 160 bytes */
#define G729_BUFFER_SAMPLES 8000  /* 1 second of 8 kHz signed linear audio */
#define G729_OUTBUF_BYTES   (G729_FRAME_LEN * (G729_BUFFER_SAMPLES / G729_SAMPLES))
#define G729_MAX_PLC_FRAMES 10    /* Cap PLC synthesis per lost frame at 100 ms */
#define G729_MAX_LOST_RUN   50    /* Conceal at most 50 lost packets in a row (1 s at 20 ms) */

struct g729_decode_result {
	int samples_written;  /* Number of PCM samples appended to dst */
	int speech_frames;    /* Number of 10-byte active speech frames decoded */
	int sid_frames;       /* Number of 2-byte Annex B SID frames decoded */
	int plc_frames;       /* Number of PLC/CNG erasure frames generated */
	int malformed;        /* Non-zero if trailing/invalid length was ignored */
	int overflow;         /* Non-zero if output buffer capacity was reached */
};

/*
 * Whether to skip concealment of this frame because too many packets in a row
 * were reported lost. Debian/Ubuntu Asterisk (2016_opus_plc.patch) asks for one
 * lost frame per missing RTP sequence number, so a jump to a new stream can
 * request up to 32767 of them at once.
 *
 * Only frames with a sequence number count: jitter buffer interpolation frames
 * have none, are paced in real time, and keep Annex B comfort noise going.
 */
static inline int g729_core_skip_lost(int *lost_run, int src_len, int seqno)
{
	if (src_len > 0) {
		*lost_run = 0;
		return 0;
	}
	if (src_len < 0 || seqno == 0) {
		return 0;
	}
	if (*lost_run >= G729_MAX_LOST_RUN) {
		return 1;
	}
	(*lost_run)++;
	return 0;
}

/*
 * Decode one Asterisk G.729 voice frame (possibly empty for PLC, or containing
 * concatenated 10-byte active frames with an optional trailing 2-byte Annex B
 * SID frame per RFC 3551 section 4.5.6) into dst[cur_samples .. max_samples).
 *
 * Atomic on error: returns -1 with zero writes to dst and no decoder state
 * mutation on invalid arguments or output buffer overflow. Returns 0 on success.
 */
static inline int g729_core_decode_frame(
	bcg729DecoderChannelContextStruct *dec,
	const uint8_t *src,
	int src_len,
	int requested_samples,
	int16_t *dst,
	int cur_samples,
	int max_samples,
	struct g729_decode_result *res)
{
	int offset = 0;
	int i;

	if (res) {
		memset(res, 0, sizeof(*res));
	}
	if (!dec || !dst || cur_samples < 0 || max_samples < 0 || cur_samples > max_samples) {
		return -1;
	}
	if (src_len < 0) {
		if (res) {
			res->malformed = 1;
		}
		return -1;
	}

	/* Native PLC / untransmitted silence frame (datalen == 0).
	 * Pass NULL bitStream (not a zeroed buffer!) so bcg729 continues smooth
	 * comfort noise generation when previousFrameIsActiveFlag == 0 instead
	 * of overwriting CNG gain/LSP with an all-zero SID frame.
	 */
	if (src_len == 0) {
		int plc_count = (requested_samples >= G729_SAMPLES)
			? (requested_samples / G729_SAMPLES)
			: 1;

		if (plc_count > G729_MAX_PLC_FRAMES) {
			plc_count = G729_MAX_PLC_FRAMES;
		}
		if (plc_count > (max_samples - cur_samples) / G729_SAMPLES) {
			if (res) {
				res->overflow = 1;
			}
			return -1;
		}
		for (i = 0; i < plc_count; i++) {
			bcg729Decoder(dec, NULL, 0, 1, 0, 0, dst + cur_samples);
			cur_samples += G729_SAMPLES;
		}
		if (res) {
			res->samples_written = plc_count * G729_SAMPLES;
			res->plc_frames = plc_count;
		}
		return 0;
	}

	if (!src) {
		if (res) {
			res->malformed = 1;
		}
		return -1;
	}

	/* Pre-compute exact frame counts and validate capacity up front so overflow
	 * fails atomically with zero dst[] writes and zero decoder state mutation.
	 */
	{
		int speech_count = src_len / G729_FRAME_LEN;
		int tail = src_len % G729_FRAME_LEN;
		int has_sid = (tail == G729_SID_LEN) ? 1 : 0;
		int has_malformed_tail = (tail != 0 && tail != G729_SID_LEN) ? 1 : 0;
		int plc_fallback = (speech_count == 0 && !has_sid && has_malformed_tail) ? 1 : 0;
		int total_frames = speech_count + has_sid + plc_fallback;

		if (total_frames > (max_samples - cur_samples) / G729_SAMPLES) {
			if (res) {
				res->overflow = 1;
				if (has_malformed_tail) {
					res->malformed = 1;
				}
			}
			return -1;
		}

		if (plc_fallback) {
			/* Entire packet < 10 bytes and != 2 bytes (e.g. truncated or
			 * 8-byte G.729D): synthesize one PLC frame without reading src.
			 */
			bcg729Decoder(dec, NULL, 0, 1, 0, 0, dst + cur_samples);
			if (res) {
				res->samples_written = G729_SAMPLES;
				res->plc_frames = 1;
				res->malformed = 1;
			}
			return 0;
		}

		for (i = 0; i < speech_count; i++) {
			bcg729Decoder(dec, src + offset, G729_FRAME_LEN, 0, 0, 0, dst + cur_samples);
			cur_samples += G729_SAMPLES;
			offset += G729_FRAME_LEN;
		}

		if (has_sid) {
			bcg729Decoder(dec, src + offset, G729_SID_LEN, 0, 1, 0, dst + cur_samples);
			cur_samples += G729_SAMPLES;
			offset += G729_SID_LEN;
		}

		if (res) {
			res->samples_written = (speech_count + has_sid) * G729_SAMPLES;
			res->speech_frames = speech_count;
			res->sid_frames = has_sid;
			res->malformed = has_malformed_tail;
		}
	}

	return 0;
}

/*
 * Append signed 16-bit PCM samples into the encoder accumulation buffer with
 * strict overflow and consistency checks. Sets *is_overflow to 1 iff rejection
 * was caused by insufficient buffer capacity (0 for malformed/invalid input).
 *
 * Returns 0 on success, -1 on error.
 */
static inline int g729_core_append_slin_checked(
	int16_t *buf,
	int *cur_samples,
	int buf_cap,
	const void *src,
	int src_bytes,
	int src_samples,
	int *is_overflow)
{
	if (is_overflow) {
		*is_overflow = 0;
	}
	if (!buf || !cur_samples || buf_cap < 0) {
		return -1;
	}
	if (src_bytes == 0 && src_samples == 0) {
		return 0;
	}
	if (!src || src_bytes < 0 || src_samples < 0) {
		return -1;
	}
	if ((size_t)src_bytes != (size_t)src_samples * sizeof(int16_t)) {
		return -1;
	}
	if (*cur_samples < 0 || *cur_samples > buf_cap) {
		return -1;
	}
	if (src_samples > buf_cap - *cur_samples) {
		if (is_overflow) {
			*is_overflow = 1;
		}
		return -1;
	}

	memcpy(buf + *cur_samples, src, (size_t)src_bytes);
	*cur_samples += src_samples;
	return 0;
}

/*
 * Append signed 16-bit PCM samples into the encoder ring/linear accumulation
 * buffer with strict overflow and consistency checks.
 *
 * Returns 0 on success, -1 if input is malformed or would overflow buf_cap.
 */
static inline int g729_core_append_slin(
	int16_t *buf,
	int *cur_samples,
	int buf_cap,
	const void *src,
	int src_bytes,
	int src_samples)
{
	return g729_core_append_slin_checked(
		buf, cur_samples, buf_cap, src, src_bytes, src_samples, NULL);
}

/*
 * Encode complete 80-sample (10 ms) blocks from buf[0 .. *pending_samples) into
 * out[0 .. max_out_bytes). Any unconsumed tail samples are shifted to buf[0].
 *
 * Returns number of frames encoded (>= 0), or -1 on invalid arguments.
 */
static inline int g729_core_encode_buffered(
	bcg729EncoderChannelContextStruct *enc,
	int16_t *buf,
	int *pending_samples,
	uint8_t *out,
	int max_out_bytes,
	int *out_bytes,
	int *consumed_samples)
{
	int datalen = 0;
	int samples = 0;
	int frames = 0;

	if (out_bytes) {
		*out_bytes = 0;
	}
	if (consumed_samples) {
		*consumed_samples = 0;
	}
	if (!enc || !buf || !pending_samples || !out || max_out_bytes < 0 || *pending_samples < 0) {
		return -1;
	}

	while (*pending_samples >= G729_SAMPLES && datalen <= max_out_bytes - G729_FRAME_LEN) {
		uint8_t frame_len = 0;

		bcg729Encoder(enc, buf + samples, out + datalen, &frame_len);
		if (frame_len > G729_FRAME_LEN) {
			if (*pending_samples > 0 && samples > 0) {
				memmove(buf, buf + samples, (size_t)(*pending_samples) * sizeof(int16_t));
			}
			if (out_bytes) {
				*out_bytes = datalen;
			}
			if (consumed_samples) {
				*consumed_samples = samples;
			}
			return -1;
		}
		datalen += frame_len;
		samples += G729_SAMPLES;
		*pending_samples -= G729_SAMPLES;
		frames++;
	}

	if (*pending_samples > 0 && samples > 0) {
		memmove(buf, buf + samples, (size_t)(*pending_samples) * sizeof(int16_t));
	}

	if (out_bytes) {
		*out_bytes = datalen;
	}
	if (consumed_samples) {
		*consumed_samples = samples;
	}
	return frames;
}

#endif /* AIPBX_G729_CORE_H */
