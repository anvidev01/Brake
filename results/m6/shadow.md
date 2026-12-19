| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| k4_shadow | 3 | 0/3 | 0, 0, 0 | 0.937 [0.936-0.937] | 1.00 [1.00-1.00] | 1.01 [1.01-1.01] | 52 [35-76] | 80 [67-87] |

Shadow-mode estimator rejects that would have met their deadline (false rejects) / all estimator rejects: k4_shadow: 47/3555
