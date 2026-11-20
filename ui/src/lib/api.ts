// Client for the bridge (docs/protocol.md, "Bridge HTTP API"). IDs stay strings end to end.
import type { RunDetail, RunList } from './results';
import type { CellList } from './experiments';

export interface Reply<R = unknown> {
  command: string; // the CLI command line as typed
  rc: number;
  ok: boolean;
  status: string; // OK, NOT_FOUND, ERASED, SUBJECT_ERASING, ...
  message: string;
  text: string; // exactly what the CLI prints
  result: R | null;
}

export interface Version {
  record_id: string;
  version_id: string;
  valid_start: string; // YYYY-MM-DD
  valid_end: string | null; // null = open
  tx_start: number; // µs
  tx_end: number | null; // null = open
  payload: string;
}

export interface RecordInfo {
  record_id: string;
  retention_until: string;
  policy_class: number;
}

export interface Hold {
  hold_id: string;
  scope: string;
  record_id: string | null;
  active: boolean;
}

export interface Subject {
  external_id: string;
  token: string;
  records: RecordInfo[];
  holds: Hold[];
}

export interface SubjectQuery {
  subject: Reply<Subject>;
  records: { record: RecordInfo; history: Reply<{ versions: Version[] }> }[];
}

export interface ErasureRequest {
  request_id: string;
  token: string;
  state: string;
  recheck_day: string | null;
  blockers: { reason: string; record_id?: string; retention_until?: string; hold_id?: string }[];
  stop_after_block: boolean;
  paused: boolean;
  timestamps: Record<string, number | null>;
  needs_attention?: boolean;
  key_removal_skipped?: boolean;
  attempt?: number;
  last_error?: string;
}

export interface AuditEvent {
  seq: number;
  real_time?: number;
  event_type?: string;
  request_id?: number | string;
  token?: string;
  details?: Record<string, unknown>;
  prev_hash?: string;
  hash?: string;
  /** a line that no longer parses (tampered) comes back raw */
  malformed?: boolean;
  line?: number;
  raw?: string;
}

export interface VerifyResult {
  outcome: string; // OK, HASH_MISMATCH, CHAIN_BREAK, SEQ_GAP, CHECKPOINT_MISMATCH, MALFORMED
  ok: boolean;
  events: number;
  seq: number | null;
  detail: string;
}

export interface TamperResult {
  copy: string;
  events: number;
  seq: number;
  change: string;
  before: Reply<VerifyResult>;
  after: Reply<VerifyResult>;
  real_log_sha256: { before: string | null; after: string | null };
}

export interface TokenStatus {
  status: string; // ACTIVE or ERASED
  request_id?: string;
  state?: string;
  erased_at?: number | null;
  versions_erased?: number | null;
}

export interface DemoStep {
  step: number;
  title: string;
  lines: string[];
  commands: Reply[];
  next: number | null;
  transcript?: string[];
}

export interface EngineState {
  engine: { running: boolean; clock: string; encrypt: string; cleanup: string; config: string };
  today: string | null;
  requests: ErasureRequest[];
  demo: { done: number; next: number | null };
  audit_last_seq: number;
}

export class ApiError extends Error {
  constructor(
    public readonly status: number,
    public readonly code: string,
    message: string,
    public readonly field?: string,
  ) {
    super(message);
  }
}

async function call<T>(path: string, init?: RequestInit): Promise<T> {
  let res: Response;
  try {
    res = await fetch(path, init);
  } catch {
    throw new ApiError(0, 'NO_BRIDGE', 'Cannot reach the bridge. Is it running on port 8765?');
  }
  let body: unknown = null;
  try {
    body = await res.json();
  } catch {
    /* not JSON */
  }
  if (!res.ok) {
    const e = (body as { error?: { code?: string; message?: string; field?: string } } | null)?.error;
    throw new ApiError(res.status, e?.code ?? 'HTTP_' + res.status, e?.message ?? res.statusText, e?.field);
  }
  return body as T;
}

const json = (method: string, body?: unknown): RequestInit => ({
  method,
  headers: { 'Content-Type': 'application/json' },
  body: body === undefined ? undefined : JSON.stringify(body),
});

export const api = {
  state: () => call<EngineState>('/api/state'),
  insert: (b: { ext: string; valid_from: string; retention_until: string; policy_class: number; payload: string }) =>
    call<Reply<{ record_id: string }>>('/api/records', json('POST', b)),
  correct: (record: string, b: { ext: string; valid_from: string; valid_to?: string; payload: string }) =>
    call<Reply<{ version_ids: string[] }>>(`/api/records/${encodeURIComponent(record)}/correct`, json('POST', b)),
  retention: (record: string, b: { ext: string; retention_until: string }) =>
    call<Reply>(`/api/records/${encodeURIComponent(record)}/retention`, json('PUT', b)),
  placeHold: (b: { ext: string; scope: string; record_id?: string }) =>
    call<Reply<{ hold_id: string }>>('/api/holds', json('POST', b)),
  releaseHold: (id: string) => call<Reply>(`/api/holds/${encodeURIComponent(id)}`, json('DELETE')),
  requestErasure: (ext: string, stopAfterBlock: boolean) =>
    call<{ request: Reply<{ request_id: string }>; status: Reply<ErasureRequest> } | Reply>(
      '/api/erasure',
      json('POST', { ext, stop_after_block: stopAfterBlock }),
    ),
  erasure: (id: string) => call<Reply<ErasureRequest>>(`/api/erasure/${encodeURIComponent(id)}`),
  cancelErasure: (id: string) => call<Reply>(`/api/erasure/${encodeURIComponent(id)}`, json('DELETE')),
  resumeErasure: (id: string) => call<Reply>(`/api/erasure/${encodeURIComponent(id)}/resume`, json('POST')),
  token: (token: string) => call<Reply<TokenStatus>>(`/api/token/${encodeURIComponent(token)}`),
  audit: () => call<{ events: AuditEvent[]; command: string }>('/api/audit'),
  verify: () => call<{ verify: Reply<VerifyResult>; events: AuditEvent[] }>('/api/verify', json('POST')),
  tamper: (seq?: number) => call<TamperResult>('/api/verify/tamper', json('POST', seq === undefined ? {} : { seq })),
  results: (experiment: string) => call<RunList>(`/api/results/${encodeURIComponent(experiment)}`),
  resultCells: (experiment: string) => call<CellList>(`/api/results/${encodeURIComponent(experiment)}/cells`),
  resultRun: (experiment: string, run: string) =>
    call<RunDetail>(`/api/results/${encodeURIComponent(experiment)}/${encodeURIComponent(run)}`),
  demo: (n: number) => call<DemoStep | { restarted: true; lines: string[] }>(`/api/demo/${n}`, json('POST')),
  subject: (ext: string) => call<SubjectQuery | Reply<Subject>>(`/api/query?ext=${encodeURIComponent(ext)}`),
  asOf: (ext: string, record: string, v: string, k: string) =>
    call<Reply<{ versions: Version[] }>>(
      `/api/query?${new URLSearchParams({ ext, record, mode: 'bitemporal', v, k }).toString()}`,
    ),
};

/** GET /api/query?ext= answers a describe reply alone when the subject cannot be read. */
export function isSubjectQuery(x: SubjectQuery | Reply<Subject>): x is SubjectQuery {
  return (x as SubjectQuery).subject !== undefined;
}

/** A short value for a payload: the "value" field of a JSON payload, else the text. */
export function payloadLabel(payload: string): string {
  try {
    const p = JSON.parse(payload);
    if (p && typeof p === 'object') {
      if ('value' in p) return String((p as Record<string, unknown>).value);
      if ('text' in p) return String((p as Record<string, unknown>).text);
    }
  } catch {
    /* plain text */
  }
  return payload.length > 24 ? payload.slice(0, 23) + '…' : payload;
}

export function payloadField(payload: string): string | null {
  try {
    const p = JSON.parse(payload);
    if (p && typeof p === 'object' && typeof (p as Record<string, unknown>).field === 'string') {
      return (p as Record<string, string>).field;
    }
  } catch {
    /* plain text */
  }
  return null;
}
