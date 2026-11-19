// Client for the bridge (docs/protocol.md, "Bridge HTTP API"). IDs stay strings end to end.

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

export const api = {
  state: () => call<EngineState>('/api/state'),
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
