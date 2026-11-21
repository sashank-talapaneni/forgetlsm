// Experiment view of the Results screen (Prompt 20, ADR-31). Pure functions over the bridge's
// GET /api/results/{E1..E6}/cells answer: per cell, the median of the per-run statistics with
// the min-max range. A censored value (fewer than half the requests completed by T_max) is shown
// as "> T_max", never as a number.

import { fmtInt, fmtUs, type RunLabel } from './results';

export interface CellParams {
  cell: string;
  config: 'A' | 'B' | 'C' | 'D';
  subjects: number;
  versions: number;
  erasure_pct: number;
  deadline_s: number;
  budget: number;
  coalesce: boolean;
}

export interface Agg {
  median: number | null;
  over_tmax: boolean;
  min: number | null;
  max: number | null;
  runs: number;
  runs_over_tmax: number;
}

export interface CellRun {
  run: number;
  name: string;
  valid: boolean;
  requests: number;
  completed: number;
  censored: boolean;
  tmax_s: number;
  managed_median_us: number | null;
  write_amplification: number | null;
  replay_s: number;
}

export interface Cell {
  cell: string;
  params: CellParams;
  label: RunLabel;
  commits: string[];
  valid_runs: number;
  runs: CellRun[];
  agg: Record<string, Agg | null>;
  series: { t: number; read_current_p95: number | null; correct_p95: number | null }[];
}

export interface CellList {
  experiment: string;
  measured: true;
  cells: Cell[];
  skipped: string[];
  /** ADR-33: cells deferred to future work (hidden from the charts, listed by name). */
  deferred?: string[];
}

export type Unit = 'us' | 'ratio' | 'fraction' | 's' | 'count';

export interface Metric {
  key: string;
  label: string;
  unit: Unit;
  log: boolean;
}

export const METRICS: Metric[] = [
  { key: 'managed_median_us', label: 'Managed-file erasure latency (median of completed)', unit: 'us', log: true },
  { key: 'access_median_us', label: 'Access-removal latency (median)', unit: 'us', log: true },
  { key: 'completion_fraction', label: 'Erasures completed by T_max', unit: 'fraction', log: false },
  { key: 'deadline_missed', label: 'Deadline misses (C, D)', unit: 'count', log: false },
  { key: 'all.read_current.p50', label: 'Read latency, read_current median', unit: 'us', log: true },
  { key: 'all.read_current.p95', label: 'Read latency, read_current p95', unit: 'us', log: true },
  { key: 'all.read_current.p99', label: 'Read latency, read_current p99', unit: 'us', log: true },
  { key: 'all.correct.p95', label: 'Write latency, correct p95', unit: 'us', log: true },
  { key: 'all.correct.p99', label: 'Write latency, correct p99', unit: 'us', log: true },
  { key: 'all.read_valid_at.p95', label: 'Historical: read_valid_at p95', unit: 'us', log: true },
  { key: 'all.read_known_at.p95', label: 'Historical: read_known_at p95', unit: 'us', log: true },
  { key: 'all.read_bitemporal.p95', label: 'Historical: read_bitemporal p95', unit: 'us', log: true },
  { key: 'baseline.read_bitemporal.p95', label: 'Historical: read_bitemporal p95 before the burst', unit: 'us', log: true },
  { key: 'after.read_bitemporal.p95', label: 'Historical: read_bitemporal p95 after the burst', unit: 'us', log: true },
  { key: 'baseline.read_current.p95', label: 'read_current p95 before the burst', unit: 'us', log: true },
  { key: 'burst.read_current.p95', label: 'read_current p95 during the burst', unit: 'us', log: true },
  { key: 'write_amplification', label: 'Write amplification', unit: 'ratio', log: false },
  { key: 'replay_s', label: 'Replay time', unit: 's', log: false },
];

export interface ExperimentMeta {
  id: string;
  question: string;
  varies: string;
  metric: string;
}

export const EXPERIMENTS: ExperimentMeta[] = [
  { id: 'E1', question: 'What do the mechanisms cost normal operations?', varies: 'configuration only; no erasure in the measured phase', metric: 'all.read_current.p95' },
  { id: 'E2', question: 'How does erasure latency change with the number of requests?', varies: 'erasure fraction 0.1%, 1%, 5%, 10% of subjects, one burst', metric: 'managed_median_us' },
  { id: 'E3', question: 'How do deadline, budget and coalescing change cleanup?', varies: 'D_cleanup 1 / 5 / 30 s, budget 1 / 2 / 4, coalescing off / on, one at a time (C, D)', metric: 'managed_median_us' },
  { id: 'E4', question: 'How does data size matter?', varies: 'subjects 1,000 / 10,000 (100,000 deferred, future work); versions per record 1 / 4 / 16, one at a time', metric: 'all.read_current.p95' },
  { id: 'E5', question: 'What does cleanup do to foreground traffic?', varies: 'a 5% erasure burst versus no burst', metric: 'burst.read_current.p95' },
  { id: 'E6', question: 'What do history and tombstones do to historical queries?', varies: 'versions per record 1 / 4 / 16; before versus after the burst', metric: 'after.read_bitemporal.p95' },
];

export const metaOf = (id: string) => EXPERIMENTS.find((e) => e.id === id) ?? EXPERIMENTS[0];
export const metricOf = (key: string) => METRICS.find((m) => m.key === key) ?? METRICS[0];

const pct = (p: number) => `${p}%`;

/** The factor a cell stands for in its experiment: a sort key and a short label. */
export function factorOf(exp: string, p: CellParams): { key: number; label: string } {
  switch (exp) {
    case 'E1':
      return { key: 0, label: 'no erasure' };
    case 'E2':
      return { key: p.erasure_pct, label: pct(p.erasure_pct) };
    case 'E3':
      if (p.deadline_s !== 5) return { key: p.deadline_s === 1 ? 1 : 3, label: `deadline ${p.deadline_s} s` };
      if (p.budget !== 1) return { key: 3 + p.budget, label: `budget ${p.budget}` };
      if (p.coalesce) return { key: 9, label: 'coalescing on' };
      return { key: 2, label: 'default (5 s, B 1, off)' };
    case 'E4':
      if (p.subjects !== 10000) return { key: p.subjects < 10000 ? 0 : 2, label: `${fmtInt(p.subjects)} subjects` };
      if (p.versions !== 4) return { key: p.versions === 1 ? 3 : 5, label: `${p.versions} version${p.versions === 1 ? '' : 's'} per record` };
      return { key: 1, label: '10,000 subjects, 4 versions' };
    case 'E5':
      return p.erasure_pct === 0 ? { key: 0, label: 'no burst' } : { key: 1, label: `${pct(p.erasure_pct)} burst` };
    case 'E6':
      return { key: p.versions, label: `${p.versions} version${p.versions === 1 ? '' : 's'}` };
    default:
      return { key: 0, label: p.cell };
  }
}

export function metricValue(c: Cell, key: string): Agg | null {
  return c.agg[key] ?? null;
}

export function fmtValue(v: number, unit: Unit): string {
  switch (unit) {
    case 'us':
      return fmtUs(v);
    case 'fraction':
      return `${Math.round(v * 100)}%`;
    case 'ratio':
      return v.toFixed(v < 10 ? 2 : 1);
    case 's':
      return `${v.toFixed(1)} s`;
    default:
      return fmtInt(Math.round(v));
  }
}

/** "3.5 s (2.5–4.5 s)", "> T_max (600 s; 2 of 3 runs censored)", or "—". */
export function aggText(a: Agg | null, unit: Unit, tmaxS = 600): string {
  if (!a) return '—';
  if (a.over_tmax && a.runs === 1) return '1 run, pending at the timeout'; // ADR-33 item 3
  if (a.over_tmax) return `> T_max (${fmtInt(tmaxS)} s; ${a.runs_over_tmax} of ${a.runs} runs censored)`;
  if (a.median === null) return '—';
  const m = fmtValue(a.median, unit);
  if (a.runs < 2 || a.min === null || a.max === null || a.min === a.max) return m;
  return `${m} (${fmtValue(a.min, unit)}–${fmtValue(a.max, unit)})`;
}

export interface Group {
  key: number;
  label: string;
  bars: { config: string; cell: Cell; agg: Agg | null }[];
}

/** Bars for a metric: one group per factor value, one bar per configuration, A to D. */
export function chartGroups(exp: string, cells: Cell[], key: string): Group[] {
  const by = new Map<number, Group>();
  for (const c of cells) {
    const f = factorOf(exp, c.params);
    const g = by.get(f.key) ?? { key: f.key, label: f.label, bars: [] };
    g.bars.push({ config: c.params.config, cell: c, agg: metricValue(c, key) });
    by.set(f.key, g);
  }
  const out = [...by.values()].sort((a, b) => a.key - b.key);
  for (const g of out) g.bars.sort((a, b) => a.config.localeCompare(b.config));
  return out;
}

/** "E2 · 10,000 subjects · configs A–D · seed 42 · commit 08b406a · 3 runs per cell, median (min–max)" */
export function experimentCaption(exp: string, cells: Cell[]): string {
  if (!cells.length) return `${exp} · no runs`;
  const subj = [...new Set(cells.map((c) => c.params.subjects))].sort((a, b) => a - b);
  const cfgs = [...new Set(cells.map((c) => c.params.config))].sort();
  const seeds = [...new Set(cells.map((c) => c.label.seed))];
  const commits = [...new Set(cells.flatMap((c) => c.commits))].map((c) => c.slice(0, 7));
  const runs = [...new Set(cells.map((c) => c.runs.length))].sort();
  const dirty = cells.some((c) => c.label.dirty);
  return [
    exp,
    subj.length === 1 ? `${fmtInt(subj[0])} subjects` : `${subj.map(fmtInt).join(' / ')} subjects`,
    cfgs.length > 1 ? `configs ${cfgs.join(', ')}` : `config ${cfgs[0]}`,
    `seed ${seeds.join(', ')}`,
    `commit ${commits.join(', ') || '?'}${dirty ? ' (uncommitted changes)' : ''}`,
    `${runs.join('–')} run${runs.length === 1 && runs[0] === 1 ? '' : 's'} per cell, median (min–max)`,
  ].join(' · ');
}

/** Lines for E5: read_current or correct p95 per 1-second window, one line per burst cell. */
export function seriesLines(cells: Cell[], field: 'read_current_p95' | 'correct_p95') {
  return cells
    .filter((c) => c.series.length > 0)
    .sort((a, b) => a.params.config.localeCompare(b.params.config))
    .map((c) => ({
      config: c.params.config,
      points: c.series.filter((s) => s[field] !== null).map((s) => ({ t: s.t, v: s[field] as number })),
    }));
}
