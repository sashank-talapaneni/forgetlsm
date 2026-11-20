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

afterEach(() => vi.unstubAllGlobals());

describe('Results screen', () => {
  it('shows the empty state (never sample data) when the bridge has no measured runs', async () => {
    mockFetch(() => ({ status: 404, body: { error: { code: 'NO_RESULTS', message: 'No measured runs for PILOT yet (results/pilot is empty).' } } }));
    render(<Results />);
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
    const calls = mockFetch((url) => (url.endsWith('/api/results/PILOT') ? { status: 200, body: list } : { status: 200, body: detail(url.split('/').pop()!) }));
    render(<Results />);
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
});
