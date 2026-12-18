/*
 * Sample 10 ms G.729A frame for Asterisk translation cost benchmarking.
 *
 * SPDX-FileCopyrightText: 2024 Arkadi Shishlov <arkadi.shishlov@gmail.com>
 * SPDX-FileCopyrightText: 2026 Mahir Gul and AiPBX Contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef AIPBX_EX_G729_H
#define AIPBX_EX_G729_H

#include <stdint.h>

/* One 10 ms active G.729A frame (80 bits / 10 bytes = 80 samples at 8 kHz). */
static uint8_t ex_g729[10] = {
	0xf9, 0xa3, 0xc9, 0xe0, 0x00, 0xfa, 0xdd, 0xa9, 0x97, 0x7d,
};

#endif /* AIPBX_EX_G729_H */
