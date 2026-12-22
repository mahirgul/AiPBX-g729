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
   - Passes `NULL` (not a zeroed dummy buffer) to `bcg729Decoder()` on erased/untransmitted frames so comfort noise generation is preserved during Annex B DTX silence; passes exact `frame_len` (`10` or `2`), scales PLC frames cleanly for 20 ms+ lost packets (capped at 100 ms per packet and 50 lost packets in a row), and fixes active-to-SID CNG excitation overflow/spikes in bundled Bcg729.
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

On a modern CPU core, bundled Bcg729 (`-O3 -flto`) encodes+decodes at ~18–20 µs per
10 ms full-duplex frame (~250–350 practical concurrent transcoded calls per core
after Asterisk RTP overhead; calls using G.729 on both sides pass through at
near-zero CPU cost).

## How G.729A/B works

G.729 (**ITU-T G.729**, Annex A reduced-complexity coding, Annex B DTX/CNG) is a
narrowband **CS-ACELP** (*Conjugate-Structure Algebraic-Code-Excited Linear
Prediction*) speech codec operating at **8 kHz** and **8.0 kbit/s** (`10` bytes
per `10 ms` active frame, `2` bytes per Annex B SID comfort-noise frame, `15 ms`
algorithmic delay including `5 ms` lookahead).

### Asterisk transcoding & framing pipeline

```mermaid
flowchart LR
    subgraph TX["Encode Path (slin -> g729)"]
        direction LR
        PCM_IN["slin 8 kHz PCM (16-bit, 80 samples / 10 ms)"]
        APPEND["g729_core_append_slin (bounds-checked <= 8000 samples)"]
        ENC["bcg729Encoder (CS-ACELP 80 bits / 10 ms)"]
        RTP_OUT["RTP Payload (10*N B active + opt. 2 B SID)"]
        PCM_IN --> APPEND --> ENC --> RTP_OUT
    end

    subgraph RX["Decode Path (g729 -> slin)"]
        direction LR
        RTP_IN["RTP Payload (10*N B, 2 B SID, or 0 B erasure)"]
        PARSE["g729_core_decode_frame (atomic capacity check, RFC 3551 §4.5.6)"]
        DEC["bcg729Decoder (LP synthesis + §4.1.6 /4 overflow recovery)"]
        PCM_OUT["slin 8 kHz PCM (80 samples per 10 ms frame)"]
        RTP_IN --> PARSE --> DEC --> PCM_OUT
    end
```

### CS-ACELP encoder & decoder internals

```mermaid
flowchart TD
    subgraph Encoder["G.729A/B Encoder (10 ms frame = two 5 ms subframes)"]
        E1["140 Hz High-Pass Pre-Filter"] --> E2["10th-Order LP Analysis + LSP Quantization (18 bits)"]
        E2 --> E3["Perceptual Weighting W(z) + Open-Loop Pitch"]
        E3 --> E4["Adaptive Codebook Fractional Pitch Search (14 bits)"]
        E4 --> E5["Algebraic Fixed Codebook 4-Pulse Search (34 bits)"]
        E5 --> E6["Conjugate Gain Quantization + Encoder Taming (14 bits)"]
        E6 --> E7["Pack 80-bit Active Frame (10 B) or 15-bit SID (2 B)"]
    end

    subgraph Decoder["G.729A/B Decoder"]
        D1["Unpack Active (10 B), SID (2 B), or NULL Erasure (PLC/CNG)"]
        D1 --> D2["LSP Interpolation -> LP Coefficients a_i"]
        D1 --> D3["Reconstruct Excitation u(n) = g_p*v(n) + g_c*c(n)"]
        D2 --> D4["LP Synthesis Filter 1 / A(z) (scale u(n)/4 on overflow)"]
        D3 --> D4
        D4 --> D5["Adaptive Post-Filter + High-Pass Post-Processing -> PCM"]
    end
```

### Bit allocation (10 ms frame)

| Parameter | Subframe 1 (40 samples) | Subframe 2 (40 samples) | Total (bits) |
|---|---:|---:|---:|
| Line Spectral Pairs (LSP) | — | — | **18** |
| Adaptive codebook pitch delay + parity | 8 + 1 | 5 | **14** |
| Fixed algebraic codebook (positions + signs) | 13 + 4 | 13 + 4 | **34** |
| Conjugate-structured gains ($\hat{g}_p, \hat{g}_c$) | 7 | 7 | **14** |
| **Active speech frame total** | | | **80 bits (10 bytes = 8.0 kbit/s)** |
| **Annex B SID frame (DTX silence)** | | | **15 bits (2 bytes)** |

### Mathematical model

**1. 10th-order Linear Prediction (LP) synthesis filter**

Speech is modeled as an excitation signal $u(n)$ passed through a 10th-order
all-pole vocal-tract filter whose coefficients $\hat{a}_i$ are interpolated from
quantized Line Spectral Pairs (LSPs):

$$H(z) = \frac{1}{\hat{A}(z)} = \frac{1}{1 + \sum_{i=1}^{10} \hat{a}_i z^{-i}}, \qquad \hat{s}(n) = u(n) - \sum_{i=1}^{10} \hat{a}_i \hat{s}(n - i)$$

**2. Dual-codebook excitation (adaptive + algebraic fixed)**

Each 5 ms subframe ($N = 40$ samples) combines a pitch-periodic component $v(n)$
from past excitation with a sparse 4-pulse algebraic innovation $c(n)$:

$$u(n) = \hat{g}_p \, v(n) + \hat{g}_c \, c(n), \qquad c(n) = \sum_{k=0}^{3} s_k \, \delta(n - m_k)$$

where $s_k \in \{-1, +1\}$ are the pulse signs and $m_k \in \{0, \dots, 39\}$ lie
on four interleaved pulse tracks, enabling fast closed-loop search without
storing a large waveform codebook.

**3. Perceptual weighting & analysis-by-synthesis**

Rather than minimizing raw sample error, the encoder shapes quantization noise
under speech formants using a perceptual weighting filter $W(z)$ and minimizes
weighted squared error across each 40-sample subframe:

$$W(z) = \frac{A(z / \gamma_1)}{A(z / \gamma_2)}, \qquad E = \sum_{n=0}^{39} \left( x_w(n) - \hat{x}_w(n) \right)^2$$

**4. Steady-tone overflow recovery & encoder taming (ITU-T G.729 §3.9.2–3.9.3, §4.1.6)**

Pure periodic PBX tones (dial, ringback, busy, IVR tones) can drive adaptive
pitch gain $\hat{g}_p \ge 1$ and accumulate resonant energy inside $1/\hat{A}(z)$:

- **Encoder taming:** Maintains a 4-zone excitation error bound $E_{\text{err}}(k)$;
  whenever $\max_k E_{\text{err}}(k) > \theta_{\text{tame}}$, candidate gains
  with $\hat{g}_p \ge 0.9999$ are excluded during quantization.
- **Decoder LP overflow recovery:** If $\hat{s}(n)$ exceeds the 16-bit signed
  dynamic range during synthesis, the decoder scales the excitation vector down
  ($u'(n) = u(n) / 4$) and re-runs the LP synthesis filter to recover smoothly
  instead of locking into a clipping limit cycle.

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
# Fuzz the decoder for 60 s (needs clang and libclang-rt-dev):
# make fuzz FUZZ_TIME=60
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
