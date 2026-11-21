# Erasure table (E2, 5% of subjects erased in one burst)

E2 (5%) · 10,000 subjects · configs A, B, C, D · seed 42 · commit 08b406a · 1–3 runs per cell, median (min–max)

Medians of the per-run statistics with min–max. Managed-file latency is over completed requests; a run with fewer than half its requests clean by T_max (600 s) is censored and shown as "> T_max", never a number. Foreground p95 change = read_current p95 during the burst / before it.

| Config | Erasures completed by T_max | Block latency | Access-removal latency | Managed-file latency | Write amplification | read_current p95 change |
|---|---|---|---|---|---|---|
| A: encryption off, background cleanup | 0/500 | 4.71 ms | 4.71 ms | 1 run, pending at the timeout | 15.54 | 1.31× (1.31–1.31) |
| B: encryption on, background cleanup | 0/500 | 4.63 ms | 12.6 ms | 1 run, pending at the timeout | 15.54 | 1.21× (1.21–1.21) |
| C: encryption off, prioritized cleanup | 500/500, 500/500, 500/500 | 4.99 ms (4.96 ms–5.10 ms) | 4.99 ms (4.96 ms–5.10 ms) | 11.8 s (11.7 s–11.9 s) | 80.03 (76.75–80.07) | 0.86× (0.72–0.98) |
| D: encryption on, prioritized cleanup | 500/500, 500/500, 500/500 | 5.19 ms (5.17 ms–5.25 ms) | 13.4 ms (13.2 ms–13.5 ms) | 12.4 s (12.2 s–12.4 s) | 84.57 (84.29–86.78) | 1.07× (1.06–1.16) |
