| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b1 | 5 | 0/5 | 0, 0, 0, 0, 0 | 1.000 [1.000-1.000] | n/a | 1.03 [1.03-1.03] | 49 [48-52] | 69 [67-77] |
| k4 | 5 | 0/5 | 0, 0, 0, 0, 0 | 0.900 [0.900-0.900] | n/a | 1.00 [1.00-1.00] | 28 [25-28] | 30 [26-40] |

Duplicate executions (POST /counter): b1: 1877 [1875-1882] of 14753 [14748-14791] distinct; k4: 0 [0-0] of 14787 [14750-14793] distinct
