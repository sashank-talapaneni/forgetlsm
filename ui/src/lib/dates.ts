// Dates and times as the engine writes them (spec: valid time = days since 1970-01-01 UTC,
// transaction time = microseconds; the CLI prints days as YYYY-MM-DD).

export const MICROS_PER_DAY = 86_400_000_000;
const DATE_RE = /^(\d{4})-(\d{2})-(\d{2})$/;

/** Days since 1970-01-01 for a YYYY-MM-DD string, or null if it is not a real date. */
export function toDay(s: string): number | null {
  const m = DATE_RE.exec(s);
  if (!m) return null;
  const [y, mo, d] = [Number(m[1]), Number(m[2]), Number(m[3])];
  const t = Date.UTC(y, mo - 1, d);
  const back = new Date(t);
  if (back.getUTCFullYear() !== y || back.getUTCMonth() !== mo - 1 || back.getUTCDate() !== d) return null;
  return Math.round(t / 86_400_000);
}

export function fromDay(day: number): string {
  return new Date(day * 86_400_000).toISOString().slice(0, 10);
}

/** Transaction time (µs) as the CLI prints it, without the trailing zeros of whole seconds. */
export function formatTx(us: number): string {
  const ms = Math.floor(us / 1000);
  const iso = new Date(ms).toISOString(); // 2027-03-10T00:00:00.000Z
  const micros = String(us % 1_000_000).padStart(6, '0');
  return `${iso.slice(0, 10)} ${iso.slice(11, 19)}.${micros}`;
}

export function txToDayString(us: number): string {
  return fromDay(Math.floor(us / MICROS_PER_DAY));
}

/**
 * Checks one date field. Returns a sentence for the presenter, or null when the value is
 * fine. Same wording style as the bridge (bridge/forgetlsm_bridge/validate.py).
 */
export function checkDate(raw: string, label: string): string | null {
  const v = raw.trim();
  if (v === '') return `Enter the ${label} as YYYY-MM-DD.`;
  if (!DATE_RE.test(v)) return `'${v}' is not in the form YYYY-MM-DD, for example 2027-03-05.`;
  const day = toDay(v);
  if (day === null) return `'${v}' is not a real calendar date.`;
  const year = Number(v.slice(0, 4));
  if (year < 1970 || year > 9999) return `Use a year from 1970 to 9999.`;
  return null;
}

const EXT_RE = /^[A-Za-z0-9_.:-]{1,64}$/;

export function checkExternalId(raw: string): string | null {
  const v = raw.trim();
  if (v === '') return 'Enter a subject ID, for example S000001.';
  if (!EXT_RE.test(v)) return 'A subject ID is 1 to 64 letters, digits or . _ : - characters.';
  return null;
}
