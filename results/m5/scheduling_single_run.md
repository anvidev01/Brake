| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| k4_alifo_dl | 1 | 0/1 | 0 | 0.938 | 1.00 | 1.01 | 28 | 191 |
| k4_alifo | 1 | 0/1 | 0 | 0.937 | 1.00 | 1.01 | 25 | 175 |
| k4_fifo_nodl | 1 | 0/1 | 0 | 0.937 | 1.00 | 1.01 | 22 | 51 |
| k4_shadow | 1 | 0/1 | 0 | 0.937 | 1.00 | 1.01 | 27 | 62 |

Shadow-mode estimator rejects that would have met their deadline (false rejects) / all estimator rejects: k4_shadow: 16/968
