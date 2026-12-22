# Changelog

## 3.0 — developed December 2026

- Derived directly from the tested experimental 2.1 reference. Identity and
  technical comments only changed for 3.0; no search or evaluation retuning.
- 858 Texel-tuned MG/EG weight pairs (1,716 scalar weights), expanded classical
  evaluation, correction history, quiescence hash moves, quiet promotions,
  adaptive LMR re-search, aspiration and time management refinements.
- `eval.hpp` and `weights.hpp` retained unchanged; no `pst.hpp` or tuner build input.
- Five frozen executables tested by the developer in Fritz 11 on Windows and
  Lucas Chess / PyChess on Linux.
- New packaging: each ZIP extracts into its own named folder.
- Historical audit issues remain; see KNOWN_ISSUES.md.

## 2.0 — December 2026

- Derived from Street Tiger 1.2, itself developed from 1.1b.
- Correct terminal UCI output to `bestmove 0000` when no legal move exists.
- Update the engine identity to Street Tiger 2.0.
- Preserve the parent's classical evaluation, single-threaded search, Hash and Move Overhead options, and default feature settings.
- Prepare the first source distribution with MIT licensing scoped to original code and documentation, and separate third-party notices.
- Prepare five executable variants with matching BMP logos and two annotated demonstration games.

No further search, evaluation or tuning changes are included in 2.0. Ten audit findings remain open. See KNOWN_ISSUES.md.

## 1.0 RC1

Original closed-source public release; existing terms, tag and assets are unchanged by this preparation.
