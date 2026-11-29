# AiPBX-g729

Prebuilt **G.729** codec module (`codec_g729.so`) for the Asterisk that
[AiPBX](https://github.com/mahirgul/AiPBX) installs on Ubuntu
(x86-64 and ARM64).

Asterisk does not ship G.729. Building the module needs a compiler and the
Asterisk development headers, which most servers do not have. This repository
builds it once in CI for each supported system, tests that Asterisk loads it,
signs the result and publishes it as a release. `aipbx-codec-g729 install` on
the PBX then just downloads the right file and checks it.

## What is in it

| Part | What | Licence |
|---|---|---|
| [asterisk-g72x](https://github.com/arkadijs/asterisk-g72x) (pinned commit in `build.sh`) | Asterisk codec translator for G.729 | GPL-3.0-or-later |
| [bcg729](https://github.com/BelledonneCommunications/bcg729) (Debian package `libbcg729-0`) | The G.729 codec itself, portable C | GPL-3.0-or-later |

No licence key and no Intel IPP are used. The module is built **unchanged**
from the pinned upstream source: `build.sh` is the whole recipe. The G.729
patents expired in 2017.

bcg729 is slower than the commercial codec: plan about one CPU core per 100
calls that are converted to or from G.729. A call that uses G.729 on both
sides is passed through and costs nothing extra.

## Builds

One file per system, architecture and Asterisk package version, because an
Asterisk module only loads into the Asterisk it was built for.

| System | Architectures |
|---|---|
| Ubuntu 26.04 | amd64, arm64 |

Debian 13 (stable) has no Asterisk package at all (Asterisk is only in
Debian testing/unstable), so there is nothing to build against there. A build
will be added when the distribution ships one.

Each release has `codec_g729-<os><version>-<arch>.so`, `MANIFEST.tsv`
(Asterisk package version each file was built for), `SHA256SUMS` and
`SHA256SUMS.sig`. CI starts Asterisk with the module and checks that G.729
shows up in `core show translation` before it publishes.

If your Asterisk package version is not in `MANIFEST.tsv`, the installer builds
from source on your server instead.

## Use

On the PBX, as root:

```
aipbx-codec-g729 install     # download, verify, load
aipbx-codec-g729 status
aipbx-codec-g729 remove
```

Then tick G.729 in AiPBX under Asterisk Settings or in an extension's codec list.

## Verify a download by hand

`SHA256SUMS` is signed with an Ed25519 key. The public key is
[signing-public.pem](signing-public.pem) and is also built into
`aipbx-codec-g729`.

```
openssl pkeyutl -verify -rawin -pubin -inkey signing-public.pem \
    -in SHA256SUMS -sigfile SHA256SUMS.sig
sha256sum -c SHA256SUMS --ignore-missing
```

## Build it yourself

On a Debian or Ubuntu system, as root: `./build.sh out`. The module is
written to `out/`.

## Licence

GPL-3.0-or-later, see [LICENSE](LICENSE) and [NOTICE](NOTICE). The source for
every binary here is the pinned upstream commit plus this repository's
`build.sh`. AiPBX itself is MIT licensed; it only downloads this module at the
administrator's request and does not include it.
