# Known issues — Street Tiger 3.0

Current build preserves the tested 2.1 behaviour. The bounded December 2026
review did not establish complete correctness. Use trusted legal chess positions
in local UCI GUIs; not intended as an unattended service for untrusted input.

| ID | Status | Issue |
|---|---|---|
| A1 | High, reproduced | Non-check quiescence stalemate can return a non-draw score; early pruning before terminal checks remains. |
| A2 | High, source-confirmed | Recursive quiescence lacks repetition-history/draw checks. |
| A3 | High, reproduced | Below-root 50-move guard can mask checkmate. |
| A4 | Old mechanism removed | Phase now recomputed from material; no exhaustive regression test. |
| A5 | Root terminal test passed | Terminal `bestmove 0000` confirmed. |
| A6 | High, source-confirmed | TT searched-score key omits draw context. |
| A7 | Medium, source-confirmed | Excluded-move search can enter inappropriate static pruning. |
| A8 | Low–medium, source-confirmed | Capture-history ledger capped at 32 entries. |
| A9 | High, source-confirmed | Repetition lookback lacks a null-move boundary. |
| A10 | Low exposure, source-confirmed | Extreme signed time inputs can overflow. |
| A11 | Low exposure, source-confirmed | Invalid FEN parser result not checked. |

Source-confirmed issues were not all dynamically reproduced in this review.
Older CPU compatibility and exhaustive sanitizer coverage are unverified.
Do not interpret successful games as proof that these issues are absent.
