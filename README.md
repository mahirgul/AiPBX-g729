# AiPBX-g729

Hardened, self-contained **G.729A/B** codec translator module (`codec_g729.so`)
for **Asterisk 18 / 20 / 22** on Ubuntu & Debian (x86-64 and ARM64), bundling
**Bcg729 1.1.2** statically with zero external runtime library dependencies.

Asterisk does not ship G.729. This repository maintains a hardened Asterisk
translator wrapper (derived from [`arkadijs/asterisk-g72x`](https://github.com/arkadijs/asterisk-g72x))
and bundles unmodified [`BelledonneCommunications/bcg729`](https://github.com/BelledonneCommunications/bcg729)
v1.1.2 (`-O3 -flto -fwrapv`, symbols hidden via linker version script). CI runs
unit + AddressSanitizer/UBSan tests, builds signed prebuilt binaries for each
supported system, verifies live loading in Asterisk without `libbcg729-0`, and
publishes Ed25519-signed releases for `aipbx-codec-g729 install`.

## Improvements over stock `asterisk-g72x` + distro `libbcg729-0`

1. **Encoder heap buffer overflow guard (`lintog729_framein` / `g729_core_append_slin`):**
   - Strictly validates `f->data.ptr`, `f->datalen == f->samples * 2`, and `pvt->samples + f->samples <= 8000` before `memcpy()`.
2. **Decoder out-of-bounds read protection (`g729tolin_framein` / `g729_core_decode_frame`):**
   - Safely handles truncated, odd-length, or malformed RTP payloads (`1, 3–9, 11+` bytes) without ever reading past `f->data.ptr + f->datalen`, falling back to PLC when the whole packet is unusable.
3. **Correct Annex B CNG + multi-frame PLC:**
   - Passes `NULL` (not a zeroed dummy buffer) to `bcg729Decoder()` on erased/untransmitted frames so comfort noise generation is preserved during Annex B DTX silence; passes exact `frame_len` (`10` or `2`) and scales PLC frames cleanly for 20 ms+ lost packets (capped at 100 ms).
4. **Encoder output buffer bounds check (`lintog729_frameout`):**
   - Verifies `datalen + 10 <= pvt->t->buf_size` before every encoded frame.
5. **Lock-free atomic CLI stats (`g729 show stats` / `g729 reset stats`):**
   - Replaces the legacy racy `frame_sizes` heap pointer (`nanosleep(100ms)` + `ast_free()` use-after-free & negative-index bug) with zero-allocation atomic counters.
6. **Clean OOM & module rollback handling:**
   - Checks `initBcg729EncoderChannel()` / `initBcg729DecoderChannel()` for `NULL` and rolls back every registered translator on partial `load_module()` failure.
7. **Bundled Bcg729 1.1.2 (`-O3 -flto -fwrapv`, hidden symbols):**
   - Includes the upstream `LP2LSPConversion` division-by-zero fix (v1.1.2), ~28% faster transcoding than distro `-O2` `libbcg729-0`, zero external `libbcg729-0` runtime dependency, and zero exported `bcg729` symbols (`codecs/codec_g729.map`).

## What is in it

| Part | What | Licence |
|---|---|---|
| `codecs/codec_g729.c`, `codecs/g729_core.h` | Hardened Asterisk 18–22 translator (derived from `arkadijs/asterisk-g72x`) | GPL-3.0-or-later |
| `third_party/bcg729/` | Unmodified `BelledonneCommunications/bcg729` v1.1.2 (portable C99) | GPL-3.0-or-later |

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

Each release has `codec_g729-<os><version>-<arch>.so`, `MANIFEST.tsv`,
`SHA256SUMS` and `SHA256SUMS.sig`. If your Asterisk package version is not in
`MANIFEST.tsv`, `aipbx-codec-g729 install` automatically clones this repository
at a pinned commit and compiles locally.

## Use

On the PBX, as root:

```bash
aipbx-codec-g729 install     # download (or build), verify, load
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
make
# Optional CPU-tuned local build (e.g. AVX2):
# make clean all MARCH=-march=native
sudo make install
```

Or build a release artifact with manifest: `./build.sh out`.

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
MIT licensed; it only downloads or compiles this separate GPL-3.0 module at the
administrator's request and does not bundle it.
