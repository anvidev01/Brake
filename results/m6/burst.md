| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b1 | 3 | 3/3 | never, never, never | 0.162 [0.162-0.162] | 0.00 [0.00-0.00] | 1.43 [1.43-1.43] | 31 [26-42] | 275 [271-275] |
| b5 | 3 | 3/3 | never, never, never | 0.162 [0.162-0.162] | 0.00 [0.00-0.00] | 1.43 [1.43-1.43] | 36 [27-36] | 270 [270-272] |
| k4 | 3 | 0/3 | 0, 0, 1 | 0.965 [0.965-0.966] | 1.00 [1.00-1.00] | 1.00 [1.00-1.00] | 102 [99-106] | 107 [105-112] |
