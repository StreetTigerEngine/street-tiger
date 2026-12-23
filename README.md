# Street Tiger 3.0

**Old school engine that plays fun chess.**

John R. & Coach. — independent C++17 UCI chess engine.
Developed December 2026. Classical, single-threaded, no NNUE.

![Street Tiger logo](assets/street-tiger.png)

**~3200 Elo (internal estimate) · MIT-licensed original source · Windows / Linux · Classical evaluation**

[Source code](src/) · [3.0 release downloads](https://github.com/StreetTigerEngine/street-tiger/releases/tag/v3.0) · [Installation](#downloads-and-installation) · [Playing strength](#playing-strength-and-testing)

**[Download Street Tiger 3.0 — Windows, Linux and source code](https://github.com/StreetTigerEngine/street-tiger/releases/tag/v3.0)**

Released December 23, 2026.

## Dedication

<img src="assets/yonge-gould-2002.png" alt="The Chess Boys at Yonge and Gould, Toronto, 2002" width="665">

**The Chess Boys — Yonge and Gould, Toronto, 2002**  
*Photograph by John R., from his personal collection.*

*Dedicated to the Chess Boys of Yonge and Gould, Toronto, and to the unforgettable nights of street chess. I learned more than chess on that street corner.*

## What's new

Street Tiger 3.0 is derived directly from the tested internal 2.1 build.
The source conversion preserves search, evaluation and weights. Main gains
come from the redesigned Texel-tuned evaluation (858 MG/EG weight pairs,
725,000 labelled positions), pawn/non-pawn correction
history, quiescence hash moves and quiet promotions, and refinements to pruning,
adaptive reductions, aspiration and time management. Inherited features include
PVS, singular extensions, null move, SEE, continuation/capture history and
bucketed transposition tables. ProbCut is optional and off by default.

## Playing strength and testing

**Approximately 3200 Elo — internal estimate, not an independent CCRL rating.**
The competitive parent Street Tiger 2.1 played the following 100-game matches at
2+1. PGN header counts were checked; opponent reference ratings are supplied by
the developer and not independently calibrated.

| Opponent | Reference Elo | W | D | L | Score |
|---|---:|---:|---:|---:|---:|
| Gödel 7 | 3003 | 55 | 43 | 2 | 76.5% |
| Arasan 22.0 | 3188 | 17 | 57 | 26 | 45.5% |
| Critter 1.6a 64-bit | 3140 | 28 | 56 | 16 | 56.0% |
| Stockfish 6 64-bit | 3279 | 8 | 66 | 26 | 41.0% |
| Street Tiger 2.0 | — | 89 | 11 | 0 | 94.5% |

External total: 108 wins, 222 draws, 70 losses, 54.75% in 400 games.
Opponent-adjusted logistic estimate: approximately 3189 Elo. Direct self-play
against 2.0: 94.5% in 100 games, about +494 relative Elo. Six additional games
at 15+1: five wins, one loss. Total parent development benchmark: 506 games.
These results belong to 2.1, not a separately rated 3.0 tournament. The 3.0 source
conversion was checked in 15 fixed-depth position pairs (112 matched iterations).
Different opponent pools and hardware can change performance estimates.

## Downloads and installation

| Build | CPU requirements |
|---|---|
| Windows x64 | Baseline x86-64 |
| Windows POPCNT | x86-64 with POPCNT |
| Windows AVX2 | AVX2-capable CPU; verify all compiler target features |
| Linux x64 | Baseline x86-64 |
| Linux AVX2 | x86-64-v3 (all required features, not AVX2 alone) |

Extract the whole ZIP. Each has its own folder and matching BMP logo. Add the
executable as a UCI engine in your GUI. On Linux, use `chmod +x` if permissions
were lost in extraction. Hash defaults to 64 MB (1–4096); Move Overhead defaults
to 30 ms (0–5000). Single thread. Windows builds were loaded and played games
under Fritz 11; Linux builds played full games under Lucas Chess and PyChess.
The included BMP logos have been tested and display correctly.
Older CPU compatibility has not been comprehensively verified.

Check package integrity with `sha256sum -c SHA256SUMS.txt` (Linux) or
`Get-FileHash -Algorithm SHA256 .\<filename>` (PowerShell; compare the result).
See [examples](examples/README.md) for selected PGNs.

## Source and build

Four inputs in `src/`: `street_tiger_3_0.cpp`, `chess.hpp`, `eval.hpp`, `weights.hpp`.
C++17; GCC/MinGW-w64 recommended. `tuner.cpp` is private development tooling and
not part of the runtime build. `pst.hpp` is not required.

From the repository root, run `bash build.sh linux-x64` or
`bash build.sh linux-avx2`. Windows cross-build targets are also provided;
these are recommended rebuild commands, not a certified record of the original
Windows compiler flags. See RUNTIME-NOTICES.md and KNOWN_ISSUES.md.

## Acknowledgements and licence

Thanks to the Chess Boys, Disservin (chess-library), Tomasz Michniewski (historical
SEF inspiration), the Chess Programming Wiki and the computer chess community.
Street Tiger's original code and documentation are MIT-licensed within the scope
of LICENSE; third-party material retains its respective terms. See
THIRD_PARTY_NOTICES.txt and LICENSES. Earlier releases retain their original terms.

## Previous releases

- [Street Tiger 2.0](https://github.com/StreetTigerEngine/street-tiger/releases/tag/v2.0) — previous open-source release.
- [Street Tiger 1.0 RC1](https://github.com/StreetTigerEngine/street-tiger/releases/tag/v1.0-RC1) — original public release (closed source).
