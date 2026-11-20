// Results screen data mapping (Prompt 19, ADR-28). Pure functions over the bridge's
// GET /api/results/{experiment}[/{run}] answers; everything shown comes from files fl_bench wrote.

export interface RunLabel {
  config: string | null;
  seed: number | null;
  subjects: number | null;
  commit: string | null;
  dirty: boolean | null;
  encrypt: boolean | null;
  cleanup: string | null;
}

export interface RunListEntry {
  run: string;
  summary: Record<string, unknown>;
  files: string[];
  label?: RunLabel;
  written_at?: string | null;
}

export interface RunList {
  experiment: string;
  measured: true;
  runs: RunListEntry[];
}

export interface TimelineRow {
  seq: number;
  request_id: string;
  state: string;
  t_request: number | null;
  t_authorized: number | null;
  t_blocked: number | null;
  t_key_removed: number | null;
  t_tombstoned: number | null;
  t_clean: number | null;
  censored: boolean;
}

export interface LatencyRow {
  op: string;
  count: number;
  p50: number;
  p95: number;
  p99: number;
  max: number;
}

export interface WriteStats {
  logical_bytes: number;
  flush_bytes: number;
  compaction_write_bytes: number;
  compaction_read_bytes: number;
  wal_bytes: number;
  write_amplification: number | null;
}

export interface ColumnFamily {
  files_per_level: number[];
  live_sst_bytes: number;
  estimate_num_keys: number;
}

export interface RunDetail {
  experiment: string;
  run: string;
  measured: true;
  label: RunLabel;
  summary: {
    operations: number;
    requests: number;
    completed: number;
    censored: number;
    valid: boolean;
    unexpected_statuses: number;
    replay_s: number;
    observe_s: number;
    verify_log: string;
    phase_start_us?: Record<string, number>;
  };
  environment: Record<string, unknown>;
  timeline: TimelineRow[];
  latency: LatencyRow[];
  write: WriteStats;
  lsm: { deepest_level: number | null; column_families: Record<string, ColumnFamily> };
  cleanup: Record<string, number>;
}

// ---------- labels ----------

const nf = new Intl.NumberFormat('en-US');
export const fmtInt = (n: number) => nf.format(n);

/** "Pilot run · 10,000 subjects · config D · seed 42 · commit 69315ab (uncommitted changes)" */
export function runLabelText(experiment: string, l: RunLabel | undefined): string {
  const kind = experiment === 'PILOT' ? 'Pilot run' : `${experiment} run`;
  if (!l) return `${kind} · label not recorded`;
  const parts = [
    kind,
    l.subjects === null ? 'subjects not recorded' : `${fmtInt(l.subjects)} subjects`,
    `config ${l.config ?? '?'}`,
    `seed ${l.seed ?? '?'}`,
    `commit ${l.commit ? l.commit.slice(0, 7) : '?'}${l.dirty ? ' (uncommitted changes)' : ''}`,
  ];
  return parts.join(' · ');
}

/** The run shown first: the most recently written one (summary.json time), else the first listed. */
export function defaultRun(runs: RunListEntry[]): string | null {
  if (!runs.length) return null;
  let best = runs[0];
  for (const r of runs) if ((r.written_at ?? '') > (best.written_at ?? '')) best = r;
  return best.run;
}

export type ResultsView =
  | { kind: 'loading' }
  | { kind: 'empty'; message: string }
  | { kind: 'error'; message: string }
  | { kind: 'ready'; runs: RunListEntry[] };

/** What the screen shows for a list answer or an error from GET /api/results/PILOT. */
export function resultsView(list: RunList | null, error: { status: number; code: string; message: string } | null): ResultsView {
  if (error) {
    if (error.status === 404 && error.code === 'NO_RESULTS') return { kind: 'empty', message: error.message };
    return { kind: 'error', message: error.message };
  }
  if (!list) return { kind: 'loading' };
  const runs = (Array.isArray(list.runs) ? list.runs : []).filter((r) => Array.isArray(r.files) && r.files.includes('summary.json'));
  if (!list.measured || runs.length === 0) return { kind: 'empty', message: 'No measured runs yet.' };
  return { kind: 'ready', runs };
}

// ---------- formatting ----------

export function fmtUs(us: number): string {
  if (us < 1000) return `${fmtInt(Math.round(us))} µs`;
  if (us < 1e6) return `${(us / 1000).toFixed(us < 1e4 ? 2 : 1)} ms`;
  return `${(us / 1e6).toFixed(us < 1e7 ? 2 : 1)} s`;
}

/** A power-of-ten tick in microseconds: 1 µs, 10 µs, 100 µs, 1 ms, ... 100 s. */
export function fmtPow10Us(us: number): string {
  if (us < 1000) return `${us} µs`;
  if (us < 1e6) return `${us / 1000} ms`;
  return `${us / 1e6} s`;
}

export function fmtBytes(b: number): string {
  const u = ['B', 'KiB', 'MiB', 'GiB', 'TiB'];
  let i = 0;
  let v = b;
  while (v >= 1024 && i < u.length - 1) {
    v /= 1024;
    i++;
  }
  return i === 0 ? `${b} B` : `${v.toFixed(v < 10 ? 2 : 1)} ${u[i]}`;
}

// ---------- erasure timeline ----------

export const STEPS = [
  { key: 'eligibility', label: 'Request → authorized', from: 't_request', to: 't_authorized' },
  { key: 'block', label: 'Authorized → access blocked', from: 't_authorized', to: 't_blocked' },
  { key: 'key', label: 'Blocked → key removed', from: 't_blocked', to: 't_key_removed' },
  { key: 'tombstone', label: 'Key removed → tombstoned', from: 't_key_removed', to: 't_tombstoned' },
  { key: 'cleanup', label: 'Tombstoned → files clean', from: 't_tombstoned', to: 't_clean' },
] as const;
export type StepKey = (typeof STEPS)[number]['key'];

export interface Segment {
  step: StepKey;
  start: number; // µs since the first request of the run
  end: number;
  open: boolean; // censored: the run ended before this step finished
}

export interface GanttRow {
  seq: number;
  request_id: string;
  state: string;
  censored: boolean;
  start: number;
  segments: Segment[];
}

/**
 * One row per request, sorted by request time, with the five steps as segments. Times are
 * relative to the first request. Without a key (configs A, C) the key step is absent and the
 * tombstone step starts at the block. A censored request's next step runs open to `endUs`
 * (the last time seen in the run) and is marked open.
 */
export function ganttRows(rows: TimelineRow[]): { rows: GanttRow[]; origin: number; end: number } {
  const req = rows.filter((r) => r.t_request !== null);
  if (!req.length) return { rows: [], origin: 0, end: 0 };
  const origin = Math.min(...req.map((r) => r.t_request!));
  let last = origin;
  for (const r of req) for (const s of STEPS) if (r[s.to] !== null) last = Math.max(last, r[s.to]!);
  const out = [...req]
    .sort((a, b) => a.t_request! - b.t_request! || a.seq - b.seq)
    .map((r) => {
      const segs: Segment[] = [];
      let prev = r.t_request!;
      for (const s of STEPS) {
        const t = r[s.to];
        if (s.key === 'key' && t === null && r.t_tombstoned !== null) continue; // no key in A and C
        if (t === null) {
          if (r.censored) segs.push({ step: s.key, start: prev - origin, end: last - origin, open: true });
          break;
        }
        segs.push({ step: s.key, start: prev - origin, end: t - origin, open: false });
        prev = t;
      }
      return { seq: r.seq, request_id: r.request_id, state: r.state, censored: r.censored, start: r.t_request! - origin, segments: segs };
    });
  return { rows: out, origin, end: last - origin };
}

export interface StepStat {
  step: StepKey;
  label: string;
  n: number;
  median: number;
  p95: number;
  max: number;
}

const nearestRank = (sorted: number[], p: number) =>
  sorted[Math.max(0, Math.min(sorted.length - 1, Math.ceil((p * sorted.length) / 100) - 1))];

/** Duration of each step over the requests that finished it (nearest-rank median, p95, max). */
export function stepStats(rows: GanttRow[]): StepStat[] {
  return STEPS.map((s): StepStat | null => {
    const d = rows
      .flatMap((r) => r.segments.filter((g) => g.step === s.key && !g.open).map((g) => g.end - g.start))
      .sort((a, b) => a - b);
    return d.length
      ? { step: s.key, label: s.label, n: d.length, median: nearestRank(d, 50), p95: nearestRank(d, 95), max: d[d.length - 1] }
      : null;
  }).filter((x): x is StepStat => x !== null);
}

/** Powers of ten covering [lo, hi], for a log axis. */
export function logTicks(lo: number, hi: number): number[] {
  const a = Math.floor(Math.log10(Math.max(1, lo)));
  const b = Math.ceil(Math.log10(Math.max(1, hi)));
  const out: number[] = [];
  for (let e = a; e <= Math.max(a + 1, b); e++) out.push(10 ** e);
  return out;
}

// ---------- latency ----------

const OP_ORDER = ['insert_record', 'correct', 'read_current', 'read_valid_at', 'read_known_at', 'read_bitemporal', 'request_erasure', 'advance_clock'];
const OP_LABEL: Record<string, string> = {
  insert_record: 'insert',
  correct: 'correct',
  read_current: 'read current',
  read_valid_at: 'read valid-at',
  read_known_at: 'read known-at',
  read_bitemporal: 'read bitemporal',
  request_erasure: 'erase request',
  advance_clock: 'clock advance',
};
export const opLabel = (op: string) => OP_LABEL[op] ?? op;

/** Operations in a fixed order (writes, reads, erasure, clock), unknown ones last by name. */
export function latencyRows(rows: LatencyRow[]): LatencyRow[] {
  const rank = (op: string) => (OP_ORDER.includes(op) ? OP_ORDER.indexOf(op) : OP_ORDER.length);
  return [...rows].sort((a, b) => rank(a.op) - rank(b.op) || a.op.localeCompare(b.op));
}

// ---------- write amplification ----------

export interface WritePart {
  key: 'wal' | 'flush' | 'compaction';
  label: string;
  bytes: number;
  ratio: number; // bytes / logical bytes
}

/** WAL, flush and compaction bytes as multiples of the logical bytes; they sum to the write amplification. */
export function writeParts(w: WriteStats): WritePart[] {
  const L = w.logical_bytes || 0;
  const r = (b: number) => (L ? b / L : 0);
  return [
    { key: 'wal', label: 'WAL', bytes: w.wal_bytes, ratio: r(w.wal_bytes) },
    { key: 'flush', label: 'Flush', bytes: w.flush_bytes, ratio: r(w.flush_bytes) },
    { key: 'compaction', label: 'Compaction', bytes: w.compaction_write_bytes, ratio: r(w.compaction_write_bytes) },
  ];
}

// ---------- LSM shape ----------

const CF_ORDER = ['versions', 'subject_index', 'policy_state', 'audit_meta'];

export interface LsmShape {
  levels: number; // columns L0 .. levels-1
  maxFiles: number;
  rows: { name: string; files: number[]; total: number; bytes: number; keys: number }[];
}

/** Files per level per column family, levels trimmed to the deepest one with files (at least L0-L2). */
export function lsmShape(cfs: Record<string, ColumnFamily>): LsmShape {
  const names = Object.keys(cfs).sort(
    (a, b) => (CF_ORDER.indexOf(a) + 1 || 99) - (CF_ORDER.indexOf(b) + 1 || 99) || a.localeCompare(b),
  );
  let deepest = 2;
  let maxFiles = 0;
  for (const n of names)
    cfs[n].files_per_level.forEach((f, i) => {
      if (f > 0) deepest = Math.max(deepest, i);
      maxFiles = Math.max(maxFiles, f);
    });
  const levels = deepest + 1;
  return {
    levels,
    maxFiles,
    rows: names.map((name) => {
      const files = Array.from({ length: levels }, (_, i) => cfs[name].files_per_level[i] ?? 0);
      return { name, files, total: files.reduce((a, b) => a + b, 0), bytes: cfs[name].live_sst_bytes, keys: cfs[name].estimate_num_keys };
    }),
  };
}
