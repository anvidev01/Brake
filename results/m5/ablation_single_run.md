| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| k1 | 1 | 1/1 | never | 0.156 | 0.00 | 1.01 | 22 | 23 |
| k2 | 1 | 1/1 | never | 0.193 | 0.00 | 1.00 | 288 | 300 |
| k3 | 1 | 1/1 | never | 0.156 | 0.00 | 1.00 | 22 | 23 |
| k4 | 1 | 0/1 | 0 | 0.937 | 1.00 | 1.01 | 22 | 60 |
