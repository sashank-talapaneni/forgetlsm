import { describe, expect, it } from 'vitest';
import { erasureSteps, goneAndKept } from './erasure';
import type { ErasureRequest } from './api';

const req = (state: string, timestamps: Record<string, number | null> = {}, extra: Partial<ErasureRequest> = {}): ErasureRequest => ({
  request_id: '1805068800000000', token: 'ab', state, recheck_day: null, blockers: [], stop_after_block: false,
  paused: false, timestamps, ...extra,
});
const statuses = (r: ErasureRequest) => erasureSteps(r).steps.map((s) => s.status);

describe('erasure stepper state mapping', () => {
  it('has the seven steps of spec section 6 in order', () => {
    const m = erasureSteps(req('REQUESTED', { requested_at: 1 }));
    expect(m.steps.map((s) => s.n)).toEqual([1, 2, 3, 4, 5, 6, 7]);
    expect(m.steps.map((s) => s.state)).toEqual([
      'REQUESTED', 'AUTHORIZED', 'ACCESS_BLOCKED', 'KEY_REMOVED', 'CLEANUP_PENDING', 'CLEANUP_PENDING', 'COMPLETED',
    ]);
    expect(statuses(req('REQUESTED'))).toEqual(['done', 'current', 'pending', 'pending', 'pending', 'pending', 'pending']);
  });
  it('POSTPONED waits on step 2 (amber), with the postponement time', () => {
    const m = erasureSteps(req('POSTPONED', { requested_at: 1, postponed_at: 2 }));
    expect(m.phase).toBe('postponed');
    expect(m.steps[1]).toMatchObject({ status: 'waiting', state: 'POSTPONED', title: 'Eligibility: postponed', at: 2 });
  });
  it('a paused request (stop after the block) waits on the key step', () => {
    const r = req('ACCESS_BLOCKED', { requested_at: 1, authorized_at: 3, blocked_at: 3 }, { paused: true });
    expect(erasureSteps(r).phase).toBe('paused');
    expect(statuses(r)).toEqual(['done', 'done', 'done', 'waiting', 'pending', 'pending', 'pending']);
    expect(statuses({ ...r, paused: false })[3]).toBe('current');
  });
  it('step 2 notes a request that was postponed first and authorized later', () => {
    const m = erasureSteps(req('KEY_REMOVED', { requested_at: 1, postponed_at: 2, authorized_at: 5, blocked_at: 5, key_removed_at: 6 }));
    expect(m.steps[1]).toMatchObject({ title: 'Eligibility: authorized', at: 5, note: 'postponed first, then authorized' });
    expect(statuses(req('KEY_REMOVED'))).toEqual(['done', 'done', 'done', 'done', 'current', 'pending', 'pending']);
  });
  it('CLEANUP_PENDING runs the cleanup job (step 6)', () => {
    expect(statuses(req('CLEANUP_PENDING'))).toEqual(['done', 'done', 'done', 'done', 'done', 'current', 'pending']);
  });
  it('COMPLETED is all done, with the completion time on steps 6 and 7', () => {
    const m = erasureSteps(req('COMPLETED', { completed_at: 9 }));
    expect(m.phase).toBe('completed');
    expect(m.steps.every((s) => s.status === 'done')).toBe(true);
    expect([m.steps[5].at, m.steps[6].at]).toEqual([9, 9]);
  });
  it('CANCELLED cuts off the steps after the last one reached', () => {
    const m = erasureSteps(req('CANCELLED', { requested_at: 1, postponed_at: 2, cancelled_at: 4 }));
    expect(m.phase).toBe('cancelled');
    expect(m.cancelledAt).toBe(4);
    expect(m.steps.map((s) => s.status)).toEqual(['done', 'cancelled', 'cancelled', 'cancelled', 'cancelled', 'cancelled', 'cancelled']);
  });
  it('names the skipped key step in configurations without encryption, and flags NEEDS_ATTENTION', () => {
    const m = erasureSteps(req('CLEANUP_PENDING', {}, { key_removal_skipped: true, needs_attention: true }));
    expect(m.steps[3].title).toBe('Key removal skipped (no encryption)');
    expect(m.phase).toBe('attention');
  });
});

describe('what is gone and what stays', () => {
  it('nothing is gone before the block', () => {
    const g = goneAndKept(req('POSTPONED'));
    expect(g.gone).toEqual([]);
    expect(g.kept[0]).toMatch(/Everything/);
  });
  it('after COMPLETED: access, key, records and file bytes are gone; markers and the audit log stay', () => {
    const g = goneAndKept(req('COMPLETED'));
    expect(g.gone).toHaveLength(4);
    expect(g.gone.join(' ')).toMatch(/subject key/);
    expect(g.kept.join(' ')).toMatch(/erased marker/);
    expect(g.kept.join(' ')).toMatch(/audit log/);
  });
});
