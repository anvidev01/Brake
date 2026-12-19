| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b1 | 2 | 2/2 | never, never | 0.156 [0.156-0.156] | 0.00 [0.00-0.00] | 1.58 [1.58-1.58] | 21 [20-21] | 25 [24-26] |
| b5 | 2 | 2/2 | never, never | 0.156 [0.156-0.156] | 0.00 [0.00-0.00] | 1.55 [1.55-1.56] | 24 [21-28] | 33 [24-42] |
| k4 | 2 | 0/2 | 0, 0 | 0.937 [0.937-0.937] | 1.00 [1.00-1.00] | 1.01 [1.01-1.01] | 30 [27-34] | 66 [65-66] |
