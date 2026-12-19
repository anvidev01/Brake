| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b1 | 2 | 2/2 | never, never | 0.156 [0.156-0.156] | 0.00 [0.00-0.00] | 1.85 [1.84-1.85] | 18 [17-18] | 22 [21-23] |
| b5 | 2 | 2/2 | never, never | 0.156 [0.156-0.156] | 0.00 [0.00-0.00] | 1.83 [1.83-1.83] | 17 [17-18] | 20 [19-21] |
| k4 | 2 | 0/2 | 0, 0 | 0.937 [0.936-0.937] | 1.00 [1.00-1.00] | 1.01 [1.01-1.01] | 42 [27-57] | 65 [63-67] |
