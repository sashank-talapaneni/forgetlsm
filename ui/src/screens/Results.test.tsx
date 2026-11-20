import { afterEach, describe, expect, it, vi } from 'vitest';
import { render, screen, within } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import { Results } from './Results';

const label = { config: 'D', seed: 42, subjects: 1000, commit: '69315abe489a', dirty: true, encrypt: true, cleanup: 'prioritized' };
const list = {
  experiment: 'PILOT',
  measured: true,
  runs: [
    { run: 'D_1000', summary: { requests: 50, completed: 50, operations: 232776, replay_s: 13.0, valid: true }, files: ['summary.json'], label, written_at: '2026-11-19T23:48:00Z' },
    { run: 'D_old', summary: { requests: 50, completed: 50, operations: 232776, replay_s: 13.0, valid: true }, files: ['summary.json'], label, written_at: '2026-11-18T10:00:00Z' },
  ],
};
const detail = (run: string) => ({
  experiment: 'PILOT',
  run,
  measured: true,
  label,
  summary: { operations: 232776, requests: 2, completed: 2, censored: 0, valid: true, unexpected_statuses: 0, replay_s: 13.0, observe_s: 0, verify_log: 'OK events=402' },
  environment: { cpu_model: 'test cpu', threads: 3 },
  timeline: [
    { seq: 1, request_id: '11', state: 'COMPLETED', t_request: 0, t_authorized: 100, t_blocked: 110, t_key_removed: 120, t_tombstoned: 130, t_clean: 1000, censored: false },
    { seq: 2, request_id: '12', state: 'COMPLETED', t_request: 50, t_authorized: 200, t_blocked: 210, t_key_removed: 220, t_tombstoned: 230, t_clean: 1500, censored: false },
  ],
  latency: [{ op: 'read_current', count: 10, p50: 20, p95: 90, p99: 400, max: 900 }],
  write: { logical_bytes: 100, wal_bytes: 50, flush_bytes: 30, compaction_write_bytes: 320, compaction_read_bytes: 9, write_amplification: 4 },
  lsm: { deepest_level: 2, column_families: { versions: { files_per_level: [0, 2, 5, 0, 0, 0, 0], live_sst_bytes: 2048, estimate_num_keys: 10 } } },
  cleanup: { compact_range_calls: 322, escalated_compactions: 16 },
});

function mockFetch(handler: (url: string) => { status: number; body: unknown }) {
  const calls: string[] = [];
  vi.stubGlobal(
    'fetch',
    vi.fn(async (url: string) => {
      calls.push(url);
      const { status, body } = handler(url);
      return { ok: status < 400, status, statusText: String(status), json: async () => body } as Response;
    }),
  );
  return calls;
}

afterEach(() => {
  vi.unstubAllGlobals();
  try {
    localStorage.clear();
  } catch {
    /* none */
  }
});

const agg = (median: number | null, over = 0) => ({ median, over_tmax: median === null && over > 0, min: median, max: median, runs: 3, runs_over_tmax: over });
const e2cell = (config: string, managed: number | null, over: number) => ({
  cell: `${config}_s10000_v4_f5_dl5_b1_c0`,
  params: { cell: `${config}_s10000_v4_f5_dl5_b1_c0`, config, subjects: 10000, versions: 4, erasure_pct: 5, deadline_s: 5, budget: 1, coalesce: false },
  label: { ...label, config, subjects: 10000, commit: '08b406a6491f', dirty: false },
  commits: ['08b406a6491f'],
  valid_runs: 3,
  runs: [1, 2, 3].map((n) => ({ run: n, name: `E2_x_r${n}`, valid: true, requests: 500, completed: over ? 0 : 500, censored: over > 0, tmax_s: 600, managed_median_us: managed, write_amplification: 10, replay_s: 50 })),
  agg: { managed_median_us: agg(managed, over), 'all.read_current.p95': agg(40), write_amplification: agg(10) },
  series: [],
});

describe('Results screen', () => {
  it('shows the empty state (never sample data) when the bridge has no measured runs', async () => {
    mockFetch(() => ({ status: 404, body: { error: { code: 'NO_RESULTS', message: 'No measured runs for PILOT yet (results/pilot is empty).' } } }));
    render(<Results />);
    await userEvent.click(screen.getByRole('tab', { name: 'Pilot' }));
    expect(await screen.findByText('No measured runs yet')).toBeInTheDocument();
    expect(screen.getByText(/results\/pilot is empty/)).toBeInTheDocument();
    expect(screen.queryByRole('figure')).toBeNull();
  });

  it('shows an error, not the empty state, when the bridge is down', async () => {
    vi.stubGlobal('fetch', vi.fn(async () => Promise.reject(new Error('down'))));
    render(<Results />);
    expect(await screen.findByRole('alert')).toHaveTextContent('Cannot reach the bridge');
    expect(screen.queryByText('No measured runs yet')).toBeNull();
  });

  it('lists runs, opens the newest one and labels every figure with the run', async () => {
    const calls = mockFetch((url) =>
      url.endsWith('/cells') || url.endsWith('/api/results/E1')
        ? { status: 404, body: { error: { code: 'NO_RESULTS', message: 'none' } } }
        : url.endsWith('/api/results/PILOT')
          ? { status: 200, body: list }
          : { status: 200, body: detail(url.split('/').pop()!) },
    );
    render(<Results />);
    await userEvent.click(screen.getByRole('tab', { name: 'Pilot' }));
    const figs = await screen.findAllByRole('figure');
    expect(calls).toContain('/api/results/PILOT/D_1000');
    expect(figs).toHaveLength(5);
    for (const f of figs) {
      expect(within(f).getByText('Pilot run · 1,000 subjects · config D · seed 42 · commit 69315ab (uncommitted changes)')).toBeInTheDocument();
      expect(within(f).getByText(/Pilot run, measured/)).toBeInTheDocument();
    }
    expect(screen.getByRole('button', { name: 'D_1000' })).toHaveAttribute('aria-pressed', 'true');
    await userEvent.click(screen.getByRole('button', { name: 'D_old' }));
    await screen.findAllByRole('figure');
    expect(calls).toContain('/api/results/PILOT/D_old');
  });

  it('opens on E1 and shows its empty state when run_all has written nothing yet', async () => {
    const calls = mockFetch(() => ({ status: 404, body: { error: { code: 'NO_RESULTS', message: 'No measured runs for E1 yet.' } } }));
    render(<Results />);
    expect(screen.getByRole('tab', { name: 'E1' })).toHaveAttribute('aria-selected', 'true');
    expect(await screen.findByText('No measured runs for E1 yet')).toBeInTheDocument();
    expect(calls).toContain('/api/results/E1/cells');
    expect(screen.queryByRole('figure')).toBeNull();
  });

  it('shows E2 cells with the experiment label, and a censored cell as "> T_max", never a number', async () => {
    const cells = { experiment: 'E2', measured: true, skipped: [], cells: [e2cell('A', null, 3), e2cell('D', 3.5e6, 0)] };
    mockFetch((url) =>
      url.endsWith('/cells') ? { status: 200, body: cells } : { status: 404, body: { error: { code: 'NO_RESULTS', message: 'none' } } },
    );
    render(<Results />);
    await userEvent.click(screen.getByRole('tab', { name: 'E2' }));
    const fig = (await screen.findAllByRole('figure'))[0];
    expect(within(fig).getByText('E2 · 10,000 subjects · configs A, D · seed 42 · commit 08b406a · 3 runs per cell, median (min–max)')).toBeInTheDocument();
    expect(within(fig).getByText(/Experiment, measured/)).toBeInTheDocument();
    const table = screen.getByRole('table');
    expect(within(table).getByText('> T_max (600 s; 3 of 3 runs censored)')).toBeInTheDocument();
    expect(within(table).getByText('3.50 s')).toBeInTheDocument();
  });
});
