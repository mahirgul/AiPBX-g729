# AiPBX G.729 roadmap

- Maintain the hardened Asterisk 18–22 translator (`codecs/codec_g729.c` +
  `codecs/g729_core.h`) with unit and ASan/UBSan test coverage in CI.
- Track upstream `BelledonneCommunications/bcg729` bugfix releases cleanly in
  `third_party/bcg729/`.
- Keep Ed25519-signed Ubuntu 26.04 builds (amd64, arm64) aligned with distribution
  `asterisk-modules` updates; revisit Debian builds once Debian stable ships
  Asterisk.

Open proposals belong in [Ideas](IDEAS.md).
