| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b0 | 1 | 1/1 | 65 | 0.264 | 0.00 | 1.00 | 274 | 298 |
| b1 | 1 | 1/1 | never | 0.156 | 0.00 | 1.44 | 22 | 23 |
| b2 | 1 | 1/1 | never | 0.156 | 0.00 | 1.43 | 22 | 24 |
| b3 | 1 | 1/1 | 68 | 0.237 | 0.00 | 1.00 | 291 | 300 |
| b4 | 1 | 1/1 | never | 0.156 | 0.00 | 0.87 | 42 | 64 |
| b5 | 1 | 1/1 | never | 0.156 | 0.00 | 1.41 | 22 | 24 |
