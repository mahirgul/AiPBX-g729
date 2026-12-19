/*
 * Sample 10 ms G.729A frame for Asterisk translation cost benchmarking.
 *
 * Derived from arkadijs/asterisk-g72x (Arkadi Shishlov and contributors).
 * Modified 2026 by Mahir Gul and AiPBX Contributors: extracted standalone
 * const sample frame header for Asterisk 18/20/22 and unit tests.
 *
 * SPDX-FileCopyrightText: Arkadi Shishlov <arkadi.shishlov@gmail.com> and contributors
 * SPDX-FileCopyrightText: 2026 Mahir Gul and AiPBX Contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef AIPBX_EX_G729_H
#define AIPBX_EX_G729_H

#include <stdint.h>

/* One 10 ms active G.729A frame (80 bits / 10 bytes = 80 samples at 8 kHz). */
static const uint8_t ex_g729[10] = {
	0xf9, 0xa3, 0xc9, 0xe0, 0x00, 0xfa, 0xdd, 0xa9, 0x97, 0x7d,
};

#endif /* AIPBX_EX_G729_H */
