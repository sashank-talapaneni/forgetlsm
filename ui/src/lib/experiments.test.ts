import { describe, expect, it } from 'vitest';
import { aggText, chartGroups, experimentCaption, factorOf, seriesLines, type Agg, type Cell, type CellParams } from './experiments';

const P = (over: Partial<CellParams>): CellParams => ({
  cell: 'x',
  config: 'D',
  subjects: 10000,
  versions: 4,
  erasure_pct: 5,
  deadline_s: 5,
  budget: 1,
  coalesce: false,
  ...over,
});

const agg = (median: number | null, min: number | null, max: number | null, over = 0, runs = 3): Agg => ({
  median,
  min,
  max,
  over_tmax: median === null && over > 0,
  runs,
  runs_over_tmax: over,
});

const cell = (over: Partial<CellParams>, a: Record<string, Agg | null> = {}, series: Cell['series'] = []): Cell => ({
  cell: `${over.config ?? 'D'}_cell`,
  params: P(over),
  label: { config: over.config ?? 'D', seed: 42, subjects: over.subjects ?? 10000, commit: '08b406a6491f', dirty: false, encrypt: true, cleanup: 'prioritized' },
  commits: ['08b406a6491f'],
  valid_runs: 3,
  runs: [1, 2, 3].map((n) => ({ run: n, name: `r${n}`, valid: true, requests: 500, completed: 500, censored: false, tmax_s: 600, managed_median_us: 1, write_amplification: 1, replay_s: 1 })),
  agg: a,
  series,
});

describe('experiment view', () => {
  it('censored cells read "> T_max", never a number', () => {
    expect(aggText(agg(null, null, null, 3), 'us')).toBe('> T_max (600 s; 3 of 3 runs censored)');
    expect(aggText(agg(3.5e6, 2.5e6, 4.5e6), 'us')).toBe('3.50 s (2.50 s–4.50 s)');
    expect(aggText(agg(42, 42, 42), 'us')).toBe('42 µs');
    expect(aggText(null, 'us')).toBe('—');
    expect(aggText(agg(0.5, 0.25, 0.75), 'fraction')).toBe('50% (25%–75%)');
  });

  it('a single censored run reads "1 run, pending at the timeout" (ADR-33 item 3)', () => {
    expect(aggText(agg(null, null, null, 1, 1), 'us')).toBe('1 run, pending at the timeout');
  });

  it('names the factor each cell stands for', () => {
    expect(factorOf('E2', P({ erasure_pct: 0.1 })).label).toBe('0.1%');
    expect(factorOf('E3', P({ deadline_s: 30 })).label).toBe('deadline 30 s');
    expect(factorOf('E3', P({ budget: 4 })).label).toBe('budget 4');
    expect(factorOf('E3', P({ coalesce: true })).label).toBe('coalescing on');
    expect(factorOf('E3', P({})).label).toBe('default (5 s, B 1, off)');
    expect(factorOf('E4', P({ subjects: 100000 })).label).toBe('100,000 subjects');
    expect(factorOf('E4', P({ versions: 1 })).label).toBe('1 version per record');
    expect(factorOf('E5', P({ erasure_pct: 0 })).label).toBe('no burst');
    expect(factorOf('E6', P({ versions: 16 })).label).toBe('16 versions');
  });

  it('groups bars by factor, configurations A to D inside a group', () => {
    const cells = [
      cell({ config: 'D', erasure_pct: 10 }, { m: agg(5, 4, 6) }),
      cell({ config: 'A', erasure_pct: 10 }, { m: agg(null, null, null, 3) }),
      cell({ config: 'D', erasure_pct: 1 }, { m: agg(2, 1, 3) }),
    ];
    const g = chartGroups('E2', cells, 'm');
    expect(g.map((x) => x.label)).toEqual(['1%', '10%']);
    expect(g[1].bars.map((b) => b.config)).toEqual(['A', 'D']);
    expect(g[1].bars[0].agg?.over_tmax).toBe(true);
  });

  it('labels the experiment with subjects, configurations, seed, commit and runs', () => {
    const cells = [cell({ config: 'A', subjects: 1000 }), cell({ config: 'D', subjects: 100000 })];
    expect(experimentCaption('E4', cells)).toBe(
      'E4 · 1,000 / 100,000 subjects · configs A, D · seed 42 · commit 08b406a · 3 runs per cell, median (min–max)',
    );
  });

  it('draws E5 lines only for cells with a burst', () => {
    const lines = seriesLines(
      [
        cell({ config: 'B', erasure_pct: 0 }),
        cell({ config: 'A' }, {}, [
          { t: -1, read_current_p95: 40, correct_p95: null },
          { t: 0, read_current_p95: 90, correct_p95: 300 },
        ]),
      ],
      'read_current_p95',
    );
    expect(lines).toEqual([{ config: 'A', points: [{ t: -1, v: 40 }, { t: 0, v: 90 }] }]);
  });
});
