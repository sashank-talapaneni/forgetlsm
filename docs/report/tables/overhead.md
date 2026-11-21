# Overhead table (E1: no erasure in the measured phase)

E1 · 10,000 subjects · configs A, B, C, D · seed 42 · commit 08b406a · 3 runs per cell, median (min–max)

Each ratio is a run of B, C or D divided by the median of A's runs; median and min–max over that configuration's runs. Latencies are nearest-rank percentiles over the measured phase.

| Metric | A (absolute) | B / A | C / A | D / A |
|---|---|---|---|---|
| read_current median | 33 µs | 1.88 (1.88–1.88) | 1.00 (1.00–1.03) | 1.88 (1.88–1.94) |
| read_current p95 | 47 µs | 1.83 (1.83–1.87) | 1.04 (1.00–1.36) | 1.87 (1.85–2.19) |
| read_current p99 | 62 µs | 1.63 (1.61–1.69) | 1.08 (1.00–1.79) | 1.69 (1.68–2.89) |
| correct median | 63 µs | 1.73 (1.71–1.73) | 1.00 (1.00–1.03) | 1.73 (1.73–1.78) |
| correct p95 | 92 µs | 1.60 (1.60–1.65) | 1.03 (1.02–1.48) | 1.65 (1.62–2.00) |
| correct p99 | 135 µs | 1.34 (1.30–1.46) | 1.05 (0.96–1.81) | 1.39 (1.39–2.32) |
| read_valid_at p95 | 47 µs | 1.85 (1.83–1.87) | 1.04 (1.00–1.38) | 1.87 (1.85–2.21) |
| read_known_at p95 | 50 µs | 1.78 (1.78–1.82) | 1.04 (1.00–1.36) | 1.82 (1.80–2.14) |
| read_bitemporal p95 | 48 µs | 1.81 (1.81–1.85) | 1.04 (1.00–1.35) | 1.85 (1.83–2.19) |
| write amplification | 15.58 | 1.00 (0.99–1.01) | 1.01 (0.99–1.01) | 1.00 (1.00–1.00) |
| replay time | 9.3 s | 4.22 (4.12–4.25) | 1.03 (1.00–1.03) | 4.21 (4.18–4.21) |
