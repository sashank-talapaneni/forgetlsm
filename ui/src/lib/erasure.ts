// Maps an erasure request (GET /api/erasure/{id}, erase list) to the seven steps of spec
// section 6 for the stepper (ADR-27 item 4). The engine decides every state; this only
// says which step is done, current, waiting or cut off by a cancel.
import type { ErasureRequest } from './api';

export type StepStatus = 'done' | 'current' | 'waiting' | 'pending' | 'cancelled';

export interface Step {
  n: number;
  title: string;
  state: string; // the engine state this step enters
  status: StepStatus;
  at: number | null; // transaction time (µs) the step finished, when the engine recorded one
  note?: string;
}

export type Phase = 'running' | 'postponed' | 'paused' | 'completed' | 'cancelled' | 'attention';

export interface StepperModel {
  steps: Step[];
  phase: Phase;
  cancelledAt: number | null;
}

const ORDER = ['REQUESTED', 'POSTPONED', 'AUTHORIZED', 'ACCESS_BLOCKED', 'KEY_REMOVED', 'CLEANUP_PENDING', 'COMPLETED'];

/** How many of the seven steps the state has finished. */
function stepsDone(state: string, ts: Record<string, number | null>): number {
  switch (state) {
    case 'REQUESTED':
      return 1;
    case 'POSTPONED':
      return 1;
    case 'AUTHORIZED':
      return 2;
    case 'ACCESS_BLOCKED':
      return 3;
    case 'KEY_REMOVED':
      return 4;
    case 'CLEANUP_PENDING':
      return 5;
    case 'COMPLETED':
      return 7;
    case 'CANCELLED': {
      // the timestamps say how far it got before the cancel
      const keys = ['requested_at', 'authorized_at', 'blocked_at', 'key_removed_at', 'tombstoned_at'];
      let n = 0;
      keys.forEach((k, i) => {
        if (ts[k] != null) n = i + 1;
      });
      return n;
    }
    default:
      return 0;
  }
}

export function erasureSteps(r: ErasureRequest): StepperModel {
  const ts = r.timestamps ?? {};
  const t = (k: string) => (typeof ts[k] === 'number' ? (ts[k] as number) : null);
  const done = stepsDone(r.state, ts);
  const skipped = r.key_removal_skipped === true;

  const steps: Step[] = [
    { n: 1, title: 'Request stored', state: 'REQUESTED', status: 'pending', at: t('requested_at') },
    {
      n: 2,
      title: r.state === 'POSTPONED' ? 'Eligibility: postponed' : 'Eligibility: authorized',
      state: r.state === 'POSTPONED' ? 'POSTPONED' : 'AUTHORIZED',
      status: 'pending',
      at: t('authorized_at') ?? (r.state === 'POSTPONED' ? t('postponed_at') : null),
      note: t('postponed_at') !== null && t('authorized_at') !== null ? 'postponed first, then authorized' : undefined,
    },
    { n: 3, title: 'Access blocked', state: 'ACCESS_BLOCKED', status: 'pending', at: t('blocked_at') },
    {
      n: 4,
      title: skipped ? 'Key removal skipped (no encryption)' : 'Subject key removed',
      state: 'KEY_REMOVED',
      status: 'pending',
      at: t('key_removed_at'),
    },
    { n: 5, title: 'Tombstones written', state: 'CLEANUP_PENDING', status: 'pending', at: t('tombstoned_at') },
    { n: 6, title: 'Cleanup job', state: 'CLEANUP_PENDING', status: 'pending', at: null },
    { n: 7, title: 'File check passed', state: 'COMPLETED', status: 'pending', at: t('completed_at') },
  ];

  let phase: Phase = 'running';
  steps.forEach((s, i) => {
    if (i < done) s.status = 'done';
  });
  if (r.state === 'COMPLETED') {
    phase = 'completed';
    steps[5].at = t('completed_at');
  } else if (r.state === 'CANCELLED') {
    phase = 'cancelled';
    steps.forEach((s, i) => {
      if (i >= done) s.status = 'cancelled';
    });
  } else if (r.state === 'POSTPONED') {
    phase = 'postponed';
    steps[1].status = 'waiting';
  } else if (r.state === 'ACCESS_BLOCKED' && r.paused) {
    phase = 'paused';
    steps[3].status = 'waiting';
  } else if (done < 7 && ORDER.includes(r.state)) {
    steps[done].status = 'current';
  }
  if (r.needs_attention) phase = 'attention';
  return { steps, phase, cancelledAt: t('cancelled_at') };
}

/** Plain words for what is gone and what stays, at the request's current state (spec 6-8). */
export function goneAndKept(r: ErasureRequest): { gone: string[]; kept: string[] } {
  const done = r.state === 'CANCELLED' ? 0 : stepsDone(r.state, r.timestamps ?? {});
  const gone: string[] = [];
  const kept: string[] = [];
  if (done >= 3) gone.push('Access: every read of the subject returns ERASED, every write SUBJECT_ERASING.');
  if (done >= 4)
    gone.push(
      r.key_removal_skipped
        ? 'No key to remove: this configuration stores payloads unencrypted (the cleanup removes them).'
        : 'The subject key: its file was overwritten with zeros and deleted, so the stored ciphertext cannot be decrypted.',
    );
  if (done >= 5)
    gone.push('The records, versions, retention and hold entries, and the link from the external ID to the subject (tombstones written).');
  if (done >= 7) gone.push('The bytes in the managed data files: compaction dropped them and the file check found 0 hits.');
  if (done < 3) kept.push('Everything: until access is blocked the subject reads and writes normally.');
  else {
    kept.push('The erasure request itself (state and timestamps), keyed by the subject token.');
    kept.push('The blocked marker, so a restart still refuses every read.');
    if (done >= 5) kept.push('The erased marker: token, request ID, erased_at and versions_erased (token-status answers ERASED).');
    kept.push('The audit log events. They hold the token only, never payloads, external IDs or record IDs.');
  }
  return { gone, kept };
}
