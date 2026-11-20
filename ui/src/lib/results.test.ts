import { describe, expect, it } from 'vitest';
import {
  defaultRun,
  fmtBytes,
  fmtPow10Us,
  fmtUs,
  ganttRows,
  latencyRows,
  logTicks,
  lsmShape,
  resultsView,
  runLabelText,
  stepStats,
  writeParts,
  type RunLabel,
  type TimelineRow,
} from './results';

const row = (o: Partial<TimelineRow>): TimelineRow => ({
  seq: 1,
  request_id: '1',
  state: 'COMPLETED',
  t_request: null,
  t_authorized: null,
  t_blocked: null,
  t_key_removed: null,
  t_tombstoned: null,
  t_clean: null,
  censored: false,
  ...o,
});

const label: RunLabel = { config: 'D', seed: 42, subjects: 10000, commit: '69315abe489a', dirty: true, encrypt: true, cleanup: 'prioritized' };

describe('empty and error states', () => {
  it('404 NO_RESULTS is the empty state, with the bridge message', () => {
    const v = resultsView(null, { status: 404, code: 'NO_RESULTS', message: 'No measured runs for PILOT yet' });
    expect(v).toEqual({ kind: 'empty', message: 'No measured runs for PILOT yet' });
  });
  it('other errors are errors, not an empty state', () => {
    expect(resultsView(null, { status: 0, code: 'NO_BRIDGE', message: 'Cannot reach' }).kind).toBe('error');
  });
  it('no answer yet is loading; a list without summaries is empty', () => {
    expect(resultsView(null, null).kind).toBe('loading');
    expect(resultsView({ experiment: 'PILOT', measured: true, runs: [{ run: 'x', summary: {}, files: ['latency.csv'] }] }, null).kind).toBe('empty');
  });
  it('measured runs are ready', () => {
    const v = resultsView({ experiment: 'PILOT', measured: true, runs: [{ run: 'D_1000', summary: {}, files: ['summary.json'] }] }, null);
    expect(v.kind === 'ready' && v.runs.map((r) => r.run)).toEqual(['D_1000']);
  });
});

describe('labels', () => {
  it('names the run kind, subjects, config, seed and short commit', () => {
    expect(runLabelText('PILOT', label)).toBe('Pilot run · 10,000 subjects · config D · seed 42 · commit 69315ab (uncommitted changes)');
  });
  it('says when the subject count was not recorded', () => {
    expect(runLabelText('E1', { ...label, subjects: null, dirty: false })).toBe('E1 run · subjects not recorded · config D · seed 42 · commit 69315ab');
  });
  it('defaults to the most recently written run', () => {
    expect(
      defaultRun([
        { run: 'a', summary: {}, files: [], written_at: '2026-11-19T23:48:00Z' },
        { run: 'b', summary: {}, files: [], written_at: '2026-11-19T23:49:00Z' },
        { run: 'c', summary: {}, files: [], written_at: null },
      ]),
    ).toBe('b');
    expect(defaultRun([])).toBeNull();
  });
});

describe('erasure timeline mapping', () => {
  const done = row({ seq: 2, t_request: 1000, t_authorized: 1500, t_blocked: 1510, t_key_removed: 1520, t_tombstoned: 1530, t_clean: 4000 });
  it('five segments relative to the first request, sorted by request time', () => {
    const later = row({ seq: 1, request_id: '9', t_request: 2000, t_authorized: 2100, t_blocked: 2110, t_key_removed: 2120, t_tombstoned: 2130, t_clean: 3000 });
    const g = ganttRows([later, done]);
    expect(g.origin).toBe(1000);
    expect(g.end).toBe(3000);
    expect(g.rows.map((r) => r.seq)).toEqual([2, 1]);
    expect(g.rows[0].segments).toEqual([
      { step: 'eligibility', start: 0, end: 500, open: false },
      { step: 'block', start: 500, end: 510, open: false },
      { step: 'key', start: 510, end: 520, open: false },
      { step: 'tombstone', start: 520, end: 530, open: false },
      { step: 'cleanup', start: 530, end: 3000, open: false },
    ]);
    expect(g.rows[1].start).toBe(1000);
  });
  it('without a key (A, C) the tombstone step starts at the block', () => {
    const noKey = row({ t_request: 0, t_authorized: 10, t_blocked: 20, t_tombstoned: 35, t_clean: 50 });
    const segs = ganttRows([noKey]).rows[0].segments;
    expect(segs.map((s) => s.step)).toEqual(['eligibility', 'block', 'tombstone', 'cleanup']);
    expect(segs[2]).toEqual({ step: 'tombstone', start: 20, end: 35, open: false });
  });
  it('a censored request runs its unfinished step open to the end of the run', () => {
    const cens = row({ seq: 3, state: 'CLEANUP_PENDING', censored: true, t_request: 1200, t_authorized: 1300, t_blocked: 1310, t_key_removed: 1320, t_tombstoned: 1330 });
    const g = ganttRows([done, cens]);
    const segs = g.rows[1].segments;
    const last = segs[segs.length - 1];
    expect(last).toEqual({ step: 'cleanup', start: 330, end: 3000, open: true });
  });
  it('step statistics skip open segments', () => {
    const cens = row({ seq: 3, censored: true, t_request: 1000, t_authorized: 1100 });
    const s = stepStats(ganttRows([done, cens]).rows);
    const elig = s.find((x) => x.step === 'eligibility')!;
    expect(elig).toMatchObject({ n: 2, median: 100, max: 500 });
    expect(s.find((x) => x.step === 'cleanup')).toMatchObject({ n: 1, median: 2470 });
  });
  it('an empty timeline maps to no rows', () => {
    expect(ganttRows([])).toEqual({ rows: [], origin: 0, end: 0 });
    expect(stepStats([])).toEqual([]);
  });
});

describe('latency, write amplification and LSM shape', () => {
  it('orders operations writes, reads, erasure, clock', () => {
    const r = latencyRows(
      ['advance_clock', 'read_current', 'zzz', 'insert_record', 'correct'].map((op) => ({ op, count: 1, p50: 1, p95: 2, p99: 3, max: 4 })),
    );
    expect(r.map((x) => x.op)).toEqual(['insert_record', 'correct', 'read_current', 'advance_clock', 'zzz']);
  });
  it('log ticks cover the range in powers of ten', () => {
    expect(logTicks(3, 2164)).toEqual([1, 10, 100, 1000, 10000]);
    expect(logTicks(50, 50)).toEqual([10, 100]);
  });
  it('write parts are multiples of logical bytes and sum to the write amplification', () => {
    const w = { logical_bytes: 100, wal_bytes: 50, flush_bytes: 30, compaction_write_bytes: 320, compaction_read_bytes: 9, write_amplification: 4 };
    const p = writeParts(w);
    expect(p.map((x) => [x.key, x.ratio])).toEqual([['wal', 0.5], ['flush', 0.3], ['compaction', 3.2]]);
    expect(p.reduce((a, b) => a + b.ratio, 0)).toBeCloseTo(4);
    expect(writeParts({ ...w, logical_bytes: 0 }).every((x) => x.ratio === 0)).toBe(true);
  });
  it('LSM shape keeps column families in schema order and trims empty deep levels', () => {
    const s = lsmShape({
      audit_meta: { files_per_level: [0, 2, 0, 0, 0, 0, 0], live_sst_bytes: 6, estimate_num_keys: 1 },
      versions: { files_per_level: [0, 2, 5, 0, 0, 0, 0], live_sst_bytes: 20, estimate_num_keys: 2 },
      subject_index: { files_per_level: [3, 1, 0, 0, 0, 0, 0], live_sst_bytes: 12, estimate_num_keys: 3 },
    });
    expect(s.rows.map((r) => r.name)).toEqual(['versions', 'subject_index', 'audit_meta']);
    expect(s.levels).toBe(3);
    expect(s.maxFiles).toBe(5);
    expect(s.rows[0]).toEqual({ name: 'versions', files: [0, 2, 5], total: 7, bytes: 20, keys: 2 });
  });
  it('a level 4 file widens the shape to L0-L4', () => {
    expect(lsmShape({ v: { files_per_level: [0, 0, 0, 0, 1], live_sst_bytes: 1, estimate_num_keys: 1 } }).levels).toBe(5);
  });
  it('labels power-of-ten ticks without decimals', () => {
    expect([1, 100, 1000, 1e5, 1e6, 1e8].map(fmtPow10Us)).toEqual(['1 µs', '100 µs', '1 ms', '100 ms', '1 s', '100 s']);
  });
  it('formats microseconds and bytes', () => {
    expect([fmtUs(116), fmtUs(2164), fmtUs(26691), fmtUs(1832251), fmtUs(16997757)]).toEqual(['116 µs', '2.16 ms', '26.7 ms', '1.83 s', '17.0 s']);
    expect([fmtBytes(512), fmtBytes(9840960), fmtBytes(3280248423)]).toEqual(['512 B', '9.39 MiB', '3.05 GiB']);
  });
});
