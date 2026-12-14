# Street Tiger 2.0

![Street Tiger logo](assets/street-tiger.png)

**Old school engine that plays fun chess.**

Street Tiger is an independently developed, single-threaded classical C++17 UCI chess engine by John R. & Coach.

Inspired by Chess Tiger, Gambit Fruit, Fritz 5.32 and the imaginative attacking chess of Mikhail Tal, Street Tiger is built for the enjoyment of chess rather than the pursuit of the highest possible engine rating. It uses handcrafted evaluation, without neural networks or external evaluation files.

## Downloads

[Street Tiger releases](https://github.com/StreetTigerEngine/street-tiger/releases)

The five Street Tiger 2.0 distribution packages are:

| Platform | Build | Requirements |
| --- | --- | --- |
| Windows 64-bit | Standard | Baseline x86-64 CPU (no POPCNT or AVX2 required by intended target) |
| Windows 64-bit | POPCNT | x86-64 CPU with POPCNT |
| Windows 64-bit | AVX2 | x86-64-v3-compatible CPU |
| Linux 64-bit | Standard | x86-64 CPU |
| Linux 64-bit | AVX2 | x86-64-v3-compatible CPU |

Each binary package includes a matching BMP engine logo, documentation, licence notices and checksums. Street Tiger 1.0 RC1 remains available as the original closed-source release. The developer reports successful testing of all three Windows builds in Fritz 11 on Windows 10 and Debian/Wine on the same hardware. Older-CPU compatibility and automatic logo display remain unverified.

## Engine features

- Alpha-beta search with Principal Variation Search (PVS).
- Iterative deepening and adaptive aspiration windows.
- Quiescence search, late-move reductions and singular extensions.
- Static exchange evaluation and history-based move ordering.
- Bucketed transposition table with static evaluation caching.
- Incremental classical evaluation and piece-square tables.
- King safety, king-zone pressure, mobility, threats and outposts.
- Pawn structure, pawn levers, passed pawns and rook activity.
- Specialized endgame evaluation and drawish-endgame scaling.
- Configurable Hash memory and Move Overhead through UCI.

## UCI configuration

| Option | Default | Advertised range |
| --- | ---: | --- |
| Hash | 64 MiB | 1–4096 MiB |
| Move Overhead | 30 ms | 0–5000 ms |

Street Tiger uses one search thread. No Threads option is exposed. Hash sizes through 128 MiB have been exercised in development checks; the advertised 4096 MiB maximum has not been validated. Choose a Hash size appropriate for available memory.

The engine uses standard UCI commands for configuration in compatible GUIs such as Fritz and Arena. The developer reports successful testing of all three Windows variants in Fritz 11 on Windows 10 and Debian/Wine, and two completed demonstration games. Arena compatibility and automatic logo display have not been confirmed.

## Building from source

To build Street Tiger 2.0 from source, use the repository root with GCC and a C++17-capable toolchain. The original `chess.hpp` and `pst.hpp` must be alongside `street_tiger_2_0.cpp` in `src/`.

Linux x86-64:

```bash
g++ -O3 -std=c++17 -pthread src/street_tiger_2_0.cpp -o street_tiger_2_0_linux_x64
```

Linux x86-64-v3:

```bash
g++ -O3 -march=x86-64-v3 -std=c++17 -pthread src/street_tiger_2_0.cpp -o street_tiger_2_0_linux_avx2
```

Windows cross-compilation from Linux (MinGW-w64 POSIX-thread toolchain; suggested reproducible flags, not authenticated flags for the supplied binaries):

```bash
x86_64-w64-mingw32-g++-posix -O3 -march=x86-64 -std=c++17 -pthread -static src/street_tiger_2_0.cpp -o Street_Tiger_2_0_Windows_x64.exe
x86_64-w64-mingw32-g++-posix -O3 -march=x86-64 -mpopcnt -std=c++17 -pthread -static src/street_tiger_2_0.cpp -o Street_Tiger_2_0_Windows_POPCNT.exe
x86_64-w64-mingw32-g++-posix -O3 -march=x86-64-v3 -std=c++17 -pthread -static src/street_tiger_2_0.cpp -o Street_Tiger_2_0_Windows_AVX2.exe
```

Both Linux targets have compiled and passed bounded UCI smoke tests in the release-preparation environment (GCC 14.2.0). These dynamically linked review binaries require glibc 2.38 and GLIBCXX_3.4.32 or compatible newer runtimes; older Linux installations may need a local rebuild. Three Windows executables were supplied by the developer (Standard x64, POPCNT, AVX2). Their PE32+ x86-64 format, embedded UCI identification strings and SHA-256 fingerprints were inspected. The supplied binaries have not been executed in the review environment; exact compiler flags and CPU compatibility have not been independently established. The developer reports successful testing of all three Windows variants under Fritz 11 on Windows 10 and Debian/Wine, and two completed practical games. The PGNs do not identify the specific executable or host OS execution method; independent per-variant runtime and CPU compatibility checks remain pending. ProbCut is disabled and cut-node LMR is enabled by default.

## Playing Strength & Testing

The Street Tiger development series has undergone thousands of test games.

The final 300-game external development benchmark for Street Tiger 2.0 was conducted at 2 minutes + 1 second increment (2+1), using the Street Tiger 1.2 pre-release build.

**Combined rating estimate: approximately 2800 Elo** (unofficial internal estimate, using the same reference opponent ratings as the RC1 benchmark).

| **Opponent** | **Rating** | **W-D-L** | **Score** |
| --- | ---: | ---: | ---: |
| Glaurung 2.2 | 2792 | 57-29-14 | 71.5% |
| Arasan 14.0.1 | 2644 | 46-33-21 | 62.5% |
| Bumblebee 1.0 | 2439 | 74-12-14 | 80.0% |
| **Total** | — | **177-74-49** | **71.3%** |

For comparison, Street Tiger 1.0 RC1 scored 47.5% against the same three opponents at 2+1 in its 300-game internal benchmark.

### Additional development testing

| Opponent | Time control | W-D-L | Score |
| --- | --- | ---: | ---: |
| Street Tiger 1.1b | 2+1 | 46-52-2 | 72.0% |
| Deep Sjeng WC2008 | 15+0 | 1-1-0 | 75.0% |

Including the 100-game head-to-head against Street Tiger 1.1b, the complete 400-game blitz benchmark scored **223 wins, 126 draws and 51 losses (71.5%)**. The two longer games are reported separately.

The benchmark results were obtained with Street Tiger 1.2, the direct development parent of Street Tiger 2.0. They represent the 2.0 development lineage, not a fresh benchmark of the published executables. The opponent ratings are historical reference values; the estimate is not an official CCRL rating.

Following a five-phase technical audit, the 2.0 development build corrected terminal UCI output (`bestmove 0000`) and updated its identity without intentionally changing its search or evaluation. In the bounded validation suite, all 20 nonterminal searches and 211 completed iteration records matched the parent in each tested configuration.

The audit identified ten other outstanding findings, including search-related limitations in terminal recognition, draw handling, repetition and transposition-table reuse. These remain open and have been accepted by the developer for trusted local desktop use, with corrections deferred to future maintenance. The audit is not a certification of complete correctness. See [KNOWN_ISSUES.md](KNOWN_ISSUES.md).

## Street Tiger 2.0 demonstration games

Two games played under Fritz 11 on December 14, 2026, at 15+0:

| Opponent | Result | Annotated PGN |
| --- | --- | --- |
| Fritz 7 | 1–0 | [Download PGN](examples/Street%20Tiger%202.0%20vs%20Fritz%207.pgn) |
| Gambit Tiger 2.0 (aggressive settings, as reported by the developer) | 1–0 | [Download PGN](examples/Street%20Tiger%202.0%20vs%20Gambit%20Tiger%202.0.pgn) |

These games are separate from the 1.2 benchmark. They are practical demonstrations, not an independent rating measurement. The specific Windows variant is not recorded in either PGN.

## A Note from the Developer — The Story Behind Street Tiger

My passion for chess began when I was ten years old. My first real chess computer was the Saitek Kasparov Blitz, released in 1990 — an 8-bit dedicated chess computer running at 10 MHz with just 1 KB of RAM.

By 2002, I was closely following the development of classical chess engines such as Fritz, Junior, Shredder and Hiarcs, playing against them and following their evolution with great interest.

I also used to play street chess on Yonge Street near Gould Street in downtown Toronto, right beside the legendary Sam the Record Man. Those experiences are where the name Street Tiger has its roots.

During development, the engine was known by its original code name, Toby. I initially considered the name Lime Tiger, but ultimately settled on Street Tiger — a name that brought together my memories of Toronto street chess and my admiration for the fighting spirit of classical chess engines.

Street Tiger takes its inspiration from Chess Tiger, Gambit Fruit, Fritz 5.32 and, above all, the imaginative and attacking chess of Mikhail Tal.

I wanted to build a chess engine that played fun chess, with a shot of Tal thrown in for good measure.

Street Tiger was never conceived to become the strongest chess engine in the world. It was built to be enjoyable to play against and entertaining to watch compete against other classical engines.

My goal with Street Tiger 2.0 is to open the source code to the computer-chess community in the same spirit of curiosity, experimentation and shared knowledge that inspired me throughout the years.

## Acknowledgements

Street Tiger is an independently developed classical C++17 UCI chess engine.

- **Tomasz Michniewski** — [Simplified Evaluation Function](https://www.chessprogramming.org/Simplified_Evaluation_Function) and foundational piece-square tables.
- **Disservin** — MIT-licensed [C++ Chess Library](https://github.com/Disservin/chess-library), providing board representation and legal move generation.
- **Chess Programming Wiki** — An invaluable educational resource for computer-chess development.
- **The computer-chess community** — For decades of research, shared knowledge and inspiration.

Street Tiger's search implementation and additional evaluation features have been developed independently, building upon established computer-chess techniques.

## Source code & licensing

Street Tiger 2.0 is planned as the project's first open-source release. The [MIT License](LICENSE) applies only to Street Tiger's original C++17 source code and original documentation for which the project has licensing rights. Disservin's chess library retains its separate MIT licence and verbatim notice in [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) and the vendored header.

The table values adapted in `src/pst.hpp` are credited to Tomasz Michniewski's Simplified Evaluation Function. No MIT licence claim is made over those published values. Only original Street Tiger wrapper code, indexing helpers and engine-specific changes in that header are covered by the project's MIT licence. See [PST-NOTICE.txt](PST-NOTICE.txt). Attribution and licence scoping do not establish redistribution rights; publication of the affected source and binaries remains pending confirmation of a lawful basis.

The earlier Street Tiger 1.0 RC1 release retains its existing distribution terms.

Feedback, testing results and contributions from the computer-chess community are welcome.

---

**Born from street chess. Inspired by Tal. Built for the love of the game.**

**John R. & Coach.**

**Street Tiger 2.0 — December 2026**
