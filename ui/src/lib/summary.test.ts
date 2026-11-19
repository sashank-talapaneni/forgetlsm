import { describe, expect, it } from 'vitest';
import { lastChange, stateTone, summarizeRequests } from './summary';
import type { ErasureRequest } from './api';

const req = (state: string, ts: Record<string, number | null> = {}): ErasureRequest => ({
  request_id: '1805068800000000', token: 'ab', state, recheck_day: null, blockers: [], stop_after_block: false,
  paused: false, timestamps: ts,
});

describe('summarizeRequests', () => {
  it('counts each state once, from the engine states only', () => {
    const s = summarizeRequests([
      req('POSTPONED'), req('ACCESS_BLOCKED'), req('CLEANUP_PENDING'), req('COMPLETED'), req('COMPLETED'), req('CANCELLED'),
    ]);
    expect(s).toEqual({ total: 6, inProgress: 2, postponed: 1, completed: 2, cancelled: 1 });
  });
  it('is all zero with no requests', () => {
    expect(summarizeRequests([])).toEqual({ total: 0, inProgress: 0, postponed: 0, completed: 0, cancelled: 0 });
  });
});

describe('stateTone and lastChange', () => {
  it('maps states to the colour roles', () => {
    expect(stateTone('POSTPONED')).toBe('amber');
    expect(stateTone('COMPLETED')).toBe('teal');
    expect(stateTone('KEY_REMOVED')).toBe('red');
  });
  it('keeps red for blocked access only (Prompt 18): before the block and after a cancel it is neutral', () => {
    expect(stateTone('ACCESS_BLOCKED')).toBe('red');
    expect(stateTone('REQUESTED')).toBe('');
    expect(stateTone('AUTHORIZED')).toBe('');
    expect(stateTone('CANCELLED')).toBe('');
  });
  it('takes the latest timestamp and ignores nulls', () => {
    expect(lastChange(req('COMPLETED', { requested_at: 5, completed_at: 9, cancelled_at: null }))).toBe(9);
    expect(lastChange(req('REQUESTED'))).toBeNull();
  });
});
