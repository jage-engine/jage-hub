# Credits

JAGE Hub is SilentFuture's own work, built on the JAGE engine. These parts come from others and keep their own terms. The full texts stand in `THIRD_PARTY_NOTICES.txt` of every packed Hub. The engine writes that file at the configure for all its libraries, so it also names some the Hub does not contain.

## In the program

| Part | For | Licence |
|---|---|---|
| libsodium | signatures | ISC |
| Opus, stb_vorbis | sound formats of the engine's asset library | BSD-3-Clause, public domain |
| OpenEXR | a decoder in the engine's asset library | BSD-3-Clause |
| Unicode data | direction, breaks and forms of text | Unicode-3.0 |
| minimp3 | a sound format | CC0-1.0 |
| Jolt Physics | physics behind the engine's sound library | MIT |
| Manifold, Clipper2 | meshes behind the engine's sound library | Apache-2.0, BSL-1.0 |
| Recast Navigation | paths behind the engine's sound library | Zlib |
| ngtcp2, picotls | network connections of the engine | MIT |

The last five rows come with an engine whose interface toolkit plays sounds.

## Beside the program

| Part | For | Licence |
|---|---|---|
| Roboto | text | Apache-2.0 |
| Noto Naskh Arabic, Noto Sans, Noto Sans Arabic, Noto Sans CJK, Noto Sans Hebrew, Noto Sans Thai, Noto Color Emoji | text in other scripts | OFL-1.1 |

## In this repository

[assets.tsv](assets.tsv) names the licence and the source of every binary file here. The icons in `hub/src/app/icons.inc` are drawn for the Hub. The app icon and the mark in the window are the engine's logo files and are outside the Apache Licence, as [NOTICE](../../NOTICE) says.
