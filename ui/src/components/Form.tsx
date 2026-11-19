import { useCallback, useState, type FormEvent, type ReactNode } from 'react';
import { AlertTriangle } from 'lucide-react';
import { ApiError, type Reply } from '../lib/api';
import { hasErrors, type Errors } from '../lib/validation';
import { useToast } from './Toasts';

/**
 * Form state shared by the Records and Erasure forms (ADR-27 item 3): client checks on blur
 * and submit; the bridge's 400 INVALID_INPUT message is shown next to the field it names;
 * an engine status (NOT_FOUND, SUBJECT_ERASING, ...) is shown under the form and as a toast.
 */
export function useForm<F extends string>(
  initial: Record<F, string>,
  validate: (v: Record<F, string>) => Errors<F>,
  opts: {
    run: (v: Record<F, string>) => Promise<Reply>;
    success: (r: Reply, v: Record<F, string>) => string;
    onDone?: (r: Reply) => void;
  },
) {
  const toast = useToast();
  const [values, setValues] = useState(initial);
  const [errors, setErrors] = useState<Errors<F>>({});
  const [server, setServer] = useState<Errors<F>>({});
  const [touched, setTouched] = useState<Partial<Record<F, boolean>>>({});
  const [busy, setBusy] = useState(false);
  const [result, setResult] = useState<Reply | null>(null);

  const set = useCallback(
    (f: F, value: string) => {
      setValues((v) => {
        const next = { ...v, [f]: value };
        if (touched[f]) setErrors((e) => ({ ...e, [f]: validate(next)[f] }));
        return next;
      });
      setServer((s) => ({ ...s, [f]: undefined }));
    },
    [touched, validate],
  );
  const blur = (f: F) => {
    setTouched((t) => ({ ...t, [f]: true }));
    setErrors((e) => ({ ...e, [f]: validate(values)[f] }));
  };
  const reset = (next?: Partial<Record<F, string>>) => {
    setValues((v) => ({ ...v, ...next }));
    setErrors({});
    setServer({});
    setTouched({});
  };

  const submit = async (ev?: FormEvent) => {
    ev?.preventDefault();
    const e = validate(values);
    setErrors(e);
    setTouched(Object.fromEntries(Object.keys(values).map((k) => [k, true])) as Record<F, boolean>);
    if (hasErrors(e)) return;
    setBusy(true);
    setServer({});
    setResult(null);
    try {
      const r = await opts.run(values);
      setResult(r);
      if (r.ok) toast.show('success', opts.success(r, values), r.command);
      else toast.show('error', `${r.status}: ${r.message || 'the engine refused'}`, r.command);
      opts.onDone?.(r);
    } catch (err) {
      if (err instanceof ApiError && err.field && err.field in values) {
        setServer({ [err.field]: err.message } as Errors<F>);
      } else {
        toast.show('error', 'The request failed', (err as Error).message);
      }
    } finally {
      setBusy(false);
    }
  };

  const error = (f: F) => errors[f] ?? server[f];
  return { values, set, blur, submit, busy, error, result, reset };
}

interface FieldProps {
  id: string;
  label: string;
  hint?: string;
  error?: string;
  wide?: boolean;
  children: (aria: { id: string; 'aria-invalid'?: true; 'aria-describedby': string }) => ReactNode;
}

export function Field({ id, label, hint, error, wide, children }: FieldProps) {
  const describedBy = [hint ? `${id}-hint` : '', error ? `${id}-err` : ''].filter(Boolean).join(' ');
  return (
    <div className={'field' + (error ? ' invalid' : '') + (wide ? ' wide' : '')}>
      <label htmlFor={id}>{label}</label>
      {children({ id, 'aria-invalid': error ? true : undefined, 'aria-describedby': describedBy })}
      {hint && (
        <span id={`${id}-hint`} className="hint">
          {hint}
        </span>
      )}
      {error && (
        <span id={`${id}-err`} className="error" role="alert">
          <AlertTriangle aria-hidden="true" />
          {error}
        </span>
      )}
    </div>
  );
}

/** The engine's answer under a form: the status line, in the colour of the outcome. */
export function ReplyLine({ reply }: { reply: Reply | null }) {
  if (!reply) return null;
  return (
    <p className={'reply-line ' + (reply.ok ? 'ok' : 'bad')} role="status">
      <span className="mono">{reply.text || reply.status}</span>
    </p>
  );
}
