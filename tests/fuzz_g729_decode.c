/*
 * SPDX-FileCopyrightText: 2026 Mahir Gul and AiPBX Contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * libFuzzer target for the G.729 decoder: one input is one call.
 *
 * The input is a list of RTP payloads, each preceded by a length byte. A length
 * of 0 is a lost packet. Payloads share one decoder, so the fuzzer can also
 * reach bugs that need a sequence of packets.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "g729_core.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	bcg729DecoderChannelContextStruct *dec = initBcg729DecoderChannel();
	int16_t *pcm = malloc(G729_BUFFER_SAMPLES * sizeof(*pcm));
	int buffered = 0;

	if (!dec || !pcm) {
		abort();
	}

	while (size > 0) {
		struct g729_decode_result res;
		size_t len = *data++;
		uint8_t *payload = NULL;

		size--;
		if (len > size) {
			len = size;
		}
		/* An exact-size copy lets ASan catch reads past the payload */
		if (len > 0) {
			payload = malloc(len);
			if (!payload) {
				abort();
			}
			memcpy(payload, data, len);
		}
		if (g729_core_decode_frame(dec, payload, (int)len, 160, pcm, buffered,
			G729_BUFFER_SAMPLES, &res) < 0) {
			buffered = 0; /* full: start again, as after a frameout */
		} else {
			buffered += res.samples_written;
			if (buffered < 0 || buffered > G729_BUFFER_SAMPLES) {
				abort();
			}
		}
		free(payload);
		data += len;
		size -= len;
	}

	free(pcm);
	closeBcg729DecoderChannel(dec);
	return 0;
}
