#  Street Tiger

**Toby 1.0 RC1 – Street Tiger Chess Engine**

Street Tiger is an independently developed, single-threaded C++17 UCI chess engine built around classic Alpha-Beta search.

Inspired by Chess Tiger, Gambit Fruit, Fritz 5.32 and the attacking spirit of Mikhail Tal, Street Tiger aims to bring a little old-school fighting chess to the modern engine arena.

## Downloads

**Latest release: Street Tiger 1.0 RC1**

[Download Street Tiger for Windows and Linux](https://github.com/StreetTigerEngine/street-tiger/releases)

- Windows 64-bit — Standard / POPCNT
- Windows 64-bit — AVX2 / x86-64-v3
- Linux 64-bit — Standard
- Linux 64-bit — AVX2 / x86-64-v3

## Playing Strength

**Estimated rating: 2606 Elo**

Based on an internal 300-game development benchmark at 2+1 time control.

Full benchmark results and additional information are available on the Releases page.

## Engine Configuration

Street Tiger is a single-threaded UCI chess engine with an internally fixed transposition-table size.

Configurable Hash and Threads options are not currently exposed through the UCI interface.

## Acknowledgements

Street Tiger uses `chess.hpp` from [Disservin's chess-library](https://github.com/Disservin/chess-library).

Many thanks to Disservin for making this C++ chess library available to the chess programming community.

Street Tiger's engine search, evaluation and development are part of the independent Street Tiger Chess Engine project.

## Source Code & Licensing

Street Tiger 1.0 RC1 is currently distributed as a closed-source chess engine, free for personal use and chess-engine testing.

The Street Tiger engine source code is not publicly available at this stage of development.

All rights to the original Street Tiger engine code are reserved.

Third-party components remain subject to their respective licences. See the `LICENSES` directory for further information.

---

Feedback, testing results and comments from the computer-chess community are welcome.

**John R. & Coach.**

**Street Tiger 1.0 RC1** 

*Old-school chess. Streetwise attitude.*
