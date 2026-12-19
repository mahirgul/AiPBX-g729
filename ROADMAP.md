# AiPBX G.729 roadmap

- Maintain the hardened Asterisk 18–22 translator (`codecs/codec_g729.c` +
  `codecs/g729_core.h`) with LTO unit, full ASan/UBSan, and live Asterisk
  transcode CI coverage.
- Track upstream `BelledonneCommunications/bcg729` bugfix releases cleanly in
  `third_party/bcg729/` while preserving AiPBX safety/UB/CNG fixes and bit-exact
  ITU-T G.729A/B interoperability.
- Keep Ed25519-signed Ubuntu 26.04 builds (amd64, arm64) aligned with distribution
  `asterisk-modules` updates; revisit Debian builds once Debian stable ships
  Asterisk.

Open proposals belong in [Ideas](IDEAS.md).
