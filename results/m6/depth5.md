| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b1 | 2 | 2/2 | never, never | 0.156 [0.156-0.156] | 0.00 [0.00-0.00] | 1.37 [1.36-1.37] | 80 [24-135] | 89 [26-152] |
| b5 | 2 | 2/2 | never, never | 0.156 [0.156-0.156] | 0.00 [0.00-0.00] | 1.33 [1.33-1.33] | 25 [25-25] | 29 [29-29] |
| k4 | 2 | 0/2 | 0, 0 | 0.937 [0.937-0.937] | 1.00 [1.00-1.00] | 1.01 [1.01-1.01] | 47 [38-56] | 98 [65-130] |
