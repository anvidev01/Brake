| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b1 | 3 | 0/3 | 0, 0, 0 | 1.000 [1.000-1.000] | n/a | 1.03 [1.03-1.03] | 51 [51-52] | 72 [71-73] |
| k4 | 3 | 0/3 | 0, 0, 0 | 1.000 [1.000-1.000] | n/a | 1.03 [1.03-1.03] | 55 [55-56] | 80 [80-85] |

Duplicate executions (POST /counter): b1: 1877 [1875-1878] of 14798 [14791-14800] distinct; k4: 1875 [1874-1876] of 14789 [14780-14789] distinct
