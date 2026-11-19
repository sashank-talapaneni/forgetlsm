import { useState, type FormEvent } from 'react';
import { AlertTriangle, History, X } from 'lucide-react';
import { checkDate } from '../lib/dates';

export interface AsOf {
  v: string; // valid day YYYY-MM-DD
  k: string; // transaction time: start of this day (UTC), YYYY-MM-DD
}

export type FieldErrors = Partial<Record<keyof AsOf, string>>;

interface Props {
  initial: AsOf;
  busy?: boolean;
  /** Messages from the bridge (400 INVALID_INPUT), shown next to the named field. */
  serverErrors?: FieldErrors;
  onSubmit: (q: AsOf) => void;
  onClear?: () => void;
}

export function validateAsOf(q: AsOf): FieldErrors {
  const e: FieldErrors = {};
  const v = checkDate(q.v, 'valid day');
  if (v) e.v = v;
  const k = checkDate(q.k, 'transaction day');
  if (k) e.k = k;
  return e;
}

/** The as-of read: "what did we know on day k about day v?" */
export function AsOfControl({ initial, busy, serverErrors = {}, onSubmit, onClear }: Props) {
  const [q, setQ] = useState<AsOf>(initial);
  const [errors, setErrors] = useState<FieldErrors>({});
  const [touched, setTouched] = useState<Partial<Record<keyof AsOf, boolean>>>({});

  const shown = (f: keyof AsOf) => errors[f] ?? serverErrors[f];

  const blur = (f: keyof AsOf) => {
    setTouched((t) => ({ ...t, [f]: true }));
    setErrors((e) => ({ ...e, [f]: validateAsOf(q)[f] }));
  };
  const change = (f: keyof AsOf, value: string) => {
    const next = { ...q, [f]: value };
    setQ(next);
    if (touched[f]) setErrors((e) => ({ ...e, [f]: validateAsOf(next)[f] }));
  };
  const submit = (ev: FormEvent) => {
    ev.preventDefault();
    const e = validateAsOf(q);
    setErrors(e);
    setTouched({ v: true, k: true });
    if (!e.v && !e.k) onSubmit({ v: q.v.trim(), k: q.k.trim() });
  };

  const field = (f: keyof AsOf, label: string, hint: string) => {
    const err = shown(f);
    return (
      <div className={'field' + (err ? ' invalid' : '')}>
        <label htmlFor={`asof-${f}`}>{label}</label>
        <input
          id={`asof-${f}`}
          name={f}
          inputMode="numeric"
          spellCheck={false}
          placeholder="YYYY-MM-DD"
          autoComplete="off"
          value={q[f]}
          aria-invalid={err ? true : undefined}
          aria-describedby={`asof-${f}-hint${err ? ` asof-${f}-err` : ''}`}
          onChange={(e) => change(f, e.target.value)}
          onBlur={() => blur(f)}
        />
        <span id={`asof-${f}-hint`} className="hint">
          {hint}
        </span>
        {err && (
          <span id={`asof-${f}-err`} className="error" role="alert">
            <AlertTriangle aria-hidden="true" />
            {err}
          </span>
        )}
      </div>
    );
  };

  return (
    <form className="asof" onSubmit={submit} noValidate aria-label="As-of read">
      {field('v', 'Valid day (v)', 'when it was true')}
      {field('k', 'Transaction day (k)', 'known at the start of this day')}
      <div className="asof-actions">
        <button type="submit" className="btn primary" disabled={busy} aria-busy={busy || undefined}>
          <History aria-hidden="true" className={busy ? 'spin' : undefined} />
          {busy ? 'Reading…' : 'Read as of'}
        </button>
        {onClear && (
          <button type="button" className="btn ghost" onClick={onClear}>
            <X aria-hidden="true" /> Clear
          </button>
        )}
      </div>
    </form>
  );
}
