// Client-side checks for the Records and Erasure forms (ADR-27 item 3). They mirror the
// bridge (bridge/forgetlsm_bridge/validate.py) so a mistake is named next to its field
// before anything reaches the engine; the bridge's 400 messages are shown the same way.
import { checkDate, checkExternalId } from './dates';

export type Errors<F extends string> = Partial<Record<F, string>>;

export const MAX_PAYLOAD = 4096;
const ID_RE = /^[0-9]{1,20}$/;

export function checkPayload(raw: string): string | null {
  const v = raw.trim();
  if (v === '') return 'Enter the payload, a JSON object such as {"field":"cgpa","value":9.2}.';
  if (v.length > MAX_PAYLOAD) return `The payload is at most ${MAX_PAYLOAD} characters.`;
  let parsed: unknown;
  try {
    parsed = JSON.parse(v);
  } catch {
    parsed = null;
  }
  if (parsed === null || typeof parsed !== 'object' || Array.isArray(parsed)) {
    return 'The payload must be a JSON object, for example {"field":"cgpa","value":9.2}.';
  }
  return null;
}

export function checkId(raw: string, what: string): string | null {
  const v = raw.trim();
  if (v === '') return `Choose the ${what}.`;
  if (!ID_RE.test(v) || (v.length === 20 && v > '18446744073709551615')) return `The ${what} is a whole number (digits only).`;
  return null;
}

/** Optional end of a half-open interval [start, end): blank = open; otherwise after the start. */
export function checkIntervalEnd(start: string, end: string): string | null {
  const e = end.trim();
  if (e === '') return null;
  const bad = checkDate(e, 'valid_to');
  if (bad) return bad;
  if (checkDate(start, 'valid_from') === null && e <= start.trim()) {
    return `valid_to must be after valid_from: [${start.trim()}, ${e}) excludes its end, so it would be empty. Leave it blank for an open end.`;
  }
  return null;
}

const put = <F extends string>(e: Errors<F>, f: F, msg: string | null) => {
  if (msg) e[f] = msg;
};

export interface InsertForm {
  ext: string;
  valid_from: string;
  retention_until: string;
  policy_class: string;
  payload: string;
}
export function validateInsert(f: InsertForm): Errors<keyof InsertForm> {
  const e: Errors<keyof InsertForm> = {};
  put(e, 'ext', checkExternalId(f.ext));
  put(e, 'valid_from', checkDate(f.valid_from, 'valid_from'));
  put(e, 'retention_until', checkDate(f.retention_until, 'retention_until'));
  put(e, 'policy_class', f.policy_class === '0' || f.policy_class === '1' ? null : 'The policy class is 0 or 1.');
  put(e, 'payload', checkPayload(f.payload));
  return e;
}

export interface CorrectForm {
  record_id: string;
  valid_from: string;
  valid_to: string;
  payload: string;
}
export function validateCorrect(f: CorrectForm): Errors<keyof CorrectForm> {
  const e: Errors<keyof CorrectForm> = {};
  put(e, 'record_id', checkId(f.record_id, 'record'));
  put(e, 'valid_from', checkDate(f.valid_from, 'valid_from'));
  put(e, 'valid_to', checkIntervalEnd(f.valid_from, f.valid_to));
  put(e, 'payload', checkPayload(f.payload));
  return e;
}

export interface RetentionForm {
  record_id: string;
  retention_until: string;
}
export function validateRetention(f: RetentionForm): Errors<keyof RetentionForm> {
  const e: Errors<keyof RetentionForm> = {};
  put(e, 'record_id', checkId(f.record_id, 'record'));
  put(e, 'retention_until', checkDate(f.retention_until, 'retention_until'));
  return e;
}

export interface HoldForm {
  scope: string;
  record_id: string;
}
export function validateHold(f: HoldForm): Errors<keyof HoldForm> {
  const e: Errors<keyof HoldForm> = {};
  if (f.scope !== 'SUBJECT' && f.scope !== 'RECORD') e.scope = 'Scope must be SUBJECT or RECORD.';
  else if (f.scope === 'RECORD') put(e, 'record_id', checkId(f.record_id, 'record for a RECORD hold'));
  else if (f.record_id.trim() !== '') e.record_id = 'A SUBJECT hold covers every record: leave the record empty.';
  return e;
}

export interface ReleaseForm {
  hold_id: string;
}
export function validateRelease(f: ReleaseForm): Errors<keyof ReleaseForm> {
  const e: Errors<keyof ReleaseForm> = {};
  put(e, 'hold_id', checkId(f.hold_id, 'hold'));
  return e;
}

export interface ErasureForm {
  ext: string;
}
export function validateErasure(f: ErasureForm): Errors<keyof ErasureForm> {
  const e: Errors<keyof ErasureForm> = {};
  put(e, 'ext', checkExternalId(f.ext));
  return e;
}

export const hasErrors = (e: object) => Object.values(e).some(Boolean);
