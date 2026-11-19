import type { ErasureRequest } from './api';

export const ACTIVE_STATES = ['REQUESTED', 'AUTHORIZED', 'ACCESS_BLOCKED', 'KEY_REMOVED', 'CLEANUP_PENDING'] as const;

export interface RequestSummary {
  total: number;
  inProgress: number; // between REQUESTED and COMPLETED, not postponed
  postponed: number;
  completed: number;
  cancelled: number;
}

export function summarizeRequests(requests: ErasureRequest[]): RequestSummary {
  const s: RequestSummary = { total: requests.length, inProgress: 0, postponed: 0, completed: 0, cancelled: 0 };
  for (const r of requests) {
    if (r.state === 'POSTPONED') s.postponed++;
    else if (r.state === 'COMPLETED') s.completed++;
    else if (r.state === 'CANCELLED') s.cancelled++;
    else if ((ACTIVE_STATES as readonly string[]).includes(r.state)) s.inProgress++;
  }
  return s;
}

/**
 * Colour role of an erasure state (ADR-27 item 7b): amber postponed, teal for a completed
 * erasure (a success), red only while access is blocked, neutral before that and when cancelled.
 */
export function stateTone(state: string): 'amber' | 'teal' | 'red' | '' {
  if (state === 'POSTPONED') return 'amber';
  if (state === 'COMPLETED') return 'teal';
  if (state === 'CANCELLED' || state === 'REQUESTED' || state === 'AUTHORIZED') return '';
  return 'red';
}

/** The most recent timestamp a request carries (transaction time, µs), or null. */
export function lastChange(r: ErasureRequest): number | null {
  const ts = Object.values(r.timestamps ?? {}).filter((t): t is number => typeof t === 'number');
  return ts.length ? Math.max(...ts) : null;
}
