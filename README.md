# AiPBX-g729

Hardened, self-contained **G.729A/B** codec translator module (`codec_g729.so`)
for **Asterisk 18 / 20 / 22** on Ubuntu & Debian (x86-64 and ARM64), bundling
**Bcg729 1.1.2** (with targeted AiPBX stability/UB/OOM/CNG fixes) statically
with zero external runtime library dependencies.

Asterisk does not ship G.729. This repository maintains a hardened Asterisk
translator wrapper (derived from [`arkadijs/asterisk-g72x`](https://github.com/arkadijs/asterisk-g72x))
and bundles [`BelledonneCommunications/bcg729`](https://github.com/BelledonneCommunications/bcg729)
v1.1.2 with targeted safety fixes (`-O3 -flto -fwrapv`, Full RELRO, symbols
hidden via linker version script). CI runs LTO unit tests + full
AddressSanitizer/UBSan checks across both the wrapper core and bundled Bcg729,
builds Ed25519-signed prebuilt binaries for each supported system, verifies ELF
isolation and live Asterisk G.729 transcoding (`file convert` roundtrips and
module unload/reload) without `libbcg729-0`, and publishes releases (including
`LICENSE` and `NOTICE`) for `aipbx-codec-g729 install` / `upgrade`.

## Improvements over stock `asterisk-g72x` + distro `libbcg729-0`

1. **Encoder heap buffer overflow guard (`lintog729_framein` / `g729_core_append_slin`):**
   - Strictly validates `f->data.ptr`, `f->datalen == f->samples * 2`, and `pvt->samples + f->samples <= 8000` before `memcpy()`.
2. **Decoder out-of-bounds read & atomic overflow protection (`g729tolin_framein` / `g729_core_decode_frame`):**
   - Safely handles truncated, odd-length, or malformed RTP payloads (`1, 3–9, 11+` bytes) without ever reading past `f->data.ptr + f->datalen`, falling back to PLC when the whole packet is unusable, and pre-validates output capacity before mutating output buffers or decoder state.
3. **Correct Annex B CNG + multi-frame PLC:**
   - Passes `NULL` (not a zeroed dummy buffer) to `bcg729Decoder()` on erased/untransmitted frames so comfort noise generation is preserved during Annex B DTX silence; passes exact `frame_len` (`10` or `2`), scales PLC frames cleanly for 20 ms+ lost packets (capped at 100 ms), and fixes active-to-SID CNG excitation overflow/spikes in bundled Bcg729.
4. **Encoder output buffer bounds check (`lintog729_frameout`):**
   - Verifies `datalen + 10 <= pvt->t->buf_size` before every encoded frame.
5. **Lock-free atomic CLI stats & safe unload (`g729 show stats` / `g729 reset stats`):**
   - Replaces the legacy racy `frame_sizes` heap pointer (`nanosleep(100ms)` + `ast_free()` use-after-free & negative-index bug) with zero-allocation atomic counters and blocks unsafe unload while active encoder/decoder channels exist.
6. **Clean OOM & module rollback handling:**
   - Checks `malloc()` inside all bundled `initBcg729*` allocators and `initBcg729EncoderChannel()` / `initBcg729DecoderChannel()` for `NULL`, rolling back every registered translator and CLI command on partial `load_module()` failure.
7. **Bundled Bcg729 1.1.2 (`-O3 -flto -fwrapv`, Full RELRO, hidden symbols):**
   - Includes the upstream `LP2LSPConversion` division-by-zero fix (v1.1.2) plus targeted AiPBX fixes for Annex B CNG spikes, `PhiScaling` underflow, `countLeadingZeros` non-positive inputs, OOM checks, and C UB (`-fsanitize=address,undefined` clean) while preserving bit-exact ITU-T G.729A/B speech interoperability; ~28% faster transcoding than distro `-O2` `libbcg729-0`, zero external `libbcg729-0` runtime dependency, and zero exported `bcg729` symbols (`codecs/codec_g729.map`).
8. **Steady-tone LP synthesis overflow recovery & encoder taming (ITU-T G.729 §3.9.2–3.9.3, §4.1.6):**
   - Incorporates LP synthesis overflow excitation scaling and encoder taming (derived from [`BelledonneCommunications/bcg729` PR #24](https://github.com/BelledonneCommunications/bcg729/pull/24) by Mustafa Gökçe, hardened with UB-safe 64-bit arithmetic) so continuous PBX dial/ringback/busy/IVR tones and tone transitions never lock the decoder into clipping limit cycles (0/200 lost tones vs 41/200 in stock Bcg729, 0 clipped samples on 3300→700 Hz overflow stress), while keeping bit-exact speech interoperability.

## What is in it

| Part | What | Licence |
|---|---|---|
| `codecs/codec_g729.c`, `codecs/g729_core.h`, `codecs/ex_g729.h` | Hardened Asterisk 18–22 translator (derived from `arkadijs/asterisk-g72x`) | GPL-3.0-or-later |
| `third_party/bcg729/` | `BelledonneCommunications/bcg729` v1.1.2 with targeted AiPBX safety/UB/OOM/CNG fixes (portable C99) | GPL-3.0-or-later |

No licence key and no Intel IPP are used. The G.729 patents expired in 2017.

On a modern CPU core, bundled Bcg729 (`-O3 -flto`) encodes+decodes at ~18 µs per
10 ms full-duplex frame (~250–350 practical concurrent transcoded calls per core
after Asterisk RTP overhead; calls using G.729 on both sides pass through at
near-zero CPU cost).

## Builds

One prebuilt file per system, architecture and Asterisk package version, because
an Asterisk module must match the Asterisk headers it was compiled against.

| System | Architectures |
|---|---|
| Ubuntu 26.04 | amd64, arm64 |

Each release has `codec_g729-<os><version>-<arch>.so`, `MANIFEST.tsv`
(6 tab-separated columns: `ast_version`, `os_id`, `os_version`, `arch`, `file`,
`module_gen`), `LICENSE`, `NOTICE`, `SHA256SUMS`, and `SHA256SUMS.sig`. If your
Asterisk package version is not in `MANIFEST.tsv` (or a release is below the
minimum hardened `module_gen`), `aipbx-codec-g729 install` automatically clones
this repository at a pinned commit and compiles locally.

## Use

On the PBX, as root:

```bash
aipbx-codec-g729 install     # download (or build), verify, load
aipbx-codec-g729 upgrade     # upgrade legacy or ABI-mismatched module safely
aipbx-codec-g729 status
aipbx-codec-g729 remove
```

In Asterisk CLI:

```
g729 show stats
g729 reset stats
```

## Build & test yourself

```bash
sudo apt-get install -y gcc make libc6-dev asterisk-dev
make test test-asan
make WERROR=-Werror
# Optional CPU-tuned local build (e.g. AVX2):
# make clean all MARCH=-march=native
sudo make install
```

Or build a release artifact with manifest (requires build dependencies installed,
or root to install them via `apt-get`; cleans intermediate objects automatically):
`./build.sh out`.

## Verify a download by hand

`SHA256SUMS` is signed with an Ed25519 key ([signing-public.pem](signing-public.pem),
also embedded in `aipbx-codec-g729`):

```bash
openssl pkeyutl -verify -rawin -pubin -inkey signing-public.pem \
    -in SHA256SUMS -sigfile SHA256SUMS.sig
sha256sum -c SHA256SUMS --ignore-missing
```

## Licence

GPL-3.0-or-later, see [LICENSE](LICENSE) and [NOTICE](NOTICE). AiPBX itself is
MIT licensed; it only downloads or compiles this separate GPL-3.0 module on the
administrator's server and does not bundle it.
