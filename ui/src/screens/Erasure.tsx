import { useCallback, useEffect, useMemo, useState } from 'react';
import {
  AlertTriangle,
  Ban,
  CheckCircle2,
  CircleSlash,
  Eraser,
  FileSearch,
  Hourglass,
  Inbox,
  KeyRound,
  Lock,
  Play,
  ShieldAlert,
  XCircle,
} from 'lucide-react';
import { Field, ReplyLine, useForm } from '../components/Form';
import { Stepper } from '../components/Stepper';
import { useToast } from '../components/Toasts';
import { api, type AuditEvent, type EngineState, type ErasureRequest, type Reply, type TokenStatus } from '../lib/api';
import { formatTx } from '../lib/dates';
import { erasureSteps, goneAndKept } from '../lib/erasure';
import { lastChange, stateTone } from '../lib/summary';
import { validateErasure, type ErasureForm } from '../lib/validation';

interface Props {
  engine: EngineState | null;
  revision: number;
  ready?: boolean;
}


export function Erasure({ engine, revision, ready = true }: Props) {
  const requests = useMemo(
    () => [...(engine?.requests ?? [])].sort((a, b) => (lastChange(b) ?? 0) - (lastChange(a) ?? 0)),
    [engine],
  );
  const [selected, setSelected] = useState<string | null>(null);
  const id = selected ?? requests[0]?.request_id ?? null;

  const f = useForm<keyof ErasureForm | 'stop'>({ ext: 'S000001', stop: 'false' }, (v) => validateErasure({ ext: v.ext }), {
    run: async (v) => {
      const r = await api.requestErasure(v.ext.trim(), v.stop === 'true');
      if ('request' in r) {
        setSelected(r.request.result?.request_id ?? null);
        return r.request;
      }
      return r;
    },
    success: (r) => `Erasure requested: ${(r.result as { request_id: string }).request_id}`,
  });

  return (
    <>
      <header className="screen-head">
        <div>
          <h1>Erasure</h1>
          <p className="muted">Request the erasure of a whole subject and follow it through the seven steps of the engine.</p>
        </div>
      </header>
      <div className="erasure-layout">
        <div className="erasure-side">
          <section className="card" aria-labelledby="req-form-title">
            <h2 id="req-form-title" className="card-title">
              Request an erasure
            </h2>
            <form className="action-form" onSubmit={f.submit} noValidate aria-label="Request an erasure">
              <Field id="er-ext" label="Subject ID" error={f.error('ext')}>
                {(a) => (
                  <input {...a} value={f.values.ext} autoComplete="off" spellCheck={false} onChange={(e) => f.set('ext', e.target.value)} onBlur={() => f.blur('ext')} />
                )}
              </Field>
              <label className="check">
                <input type="checkbox" checked={f.values.stop === 'true'} onChange={(e) => f.set('stop', String(e.target.checked))} />
                <span>
                  Stop after the block <span className="faint">(pause at ACCESS_BLOCKED; resume runs steps 4 to 7)</span>
                </span>
              </label>
              <div className="form-actions">
                <button type="submit" className="btn primary" disabled={f.busy} aria-busy={f.busy || undefined}>
                  <Eraser aria-hidden="true" /> {f.busy ? 'Requesting…' : 'Request erasure'}
                </button>
              </div>
              <ReplyLine reply={f.result} />
            </form>
          </section>
          <section className="card" aria-labelledby="req-list-title">
            <div className="section-head">
              <h2 id="req-list-title" className="card-title">
                Requests
              </h2>
              {engine && <span className="chip">{requests.length}</span>}
            </div>
            {!engine ? (
              <div className="skeleton" style={{ height: 96 }} />
            ) : requests.length === 0 ? (
              <div className="empty compact-empty">
                <Inbox aria-hidden="true" />
                <h3>No requests yet</h3>
                <p>Request an erasure above; it appears here and its steps on the right.</p>
              </div>
            ) : (
              <ul className="pick-list" role="listbox" aria-label="Erasure requests">
                {requests.map((r) => (
                  <li key={r.request_id}>
                    <button
                      role="option"
                      aria-selected={r.request_id === id}
                      className="pick"
                      onClick={() => setSelected(r.request_id)}
                    >
                      <StateChip state={r.state} />
                      <span className="mono truncate">{r.request_id}</span>
                    </button>
                  </li>
                ))}
              </ul>
            )}
          </section>
        </div>
        {id ? (
          <RequestDetail key={id} id={id} fallback={requests.find((r) => r.request_id === id)} revision={revision} ready={ready} />
        ) : (
          <section className="card empty">
            <Eraser aria-hidden="true" />
            <h3>No erasure to follow</h3>
            <p>Once a request exists, its seven steps, blockers, key and file check show here and update live.</p>
          </section>
        )}
      </div>
    </>
  );
}

export function StateChip({ state }: { state: string }) {
  const tone = stateTone(state);
  const Icon = state === 'COMPLETED' ? CheckCircle2 : state === 'POSTPONED' ? Hourglass : state === 'CANCELLED' ? CircleSlash : tone === 'red' ? ShieldAlert : null;
  return (
    <span className={'chip ' + tone}>
      {Icon && <Icon aria-hidden="true" />}
      {state}
    </span>
  );
}

function RequestDetail({ id, fallback, revision, ready }: { id: string; fallback?: ErasureRequest; revision: number; ready: boolean }) {
  const toast = useToast();
  const [reply, setReply] = useState<Reply<ErasureRequest> | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [events, setEvents] = useState<AuditEvent[]>([]);
  const [marker, setMarker] = useState<Reply<TokenStatus> | null>(null);
  const [busy, setBusy] = useState<'cancel' | 'resume' | null>(null);

  const load = useCallback(async () => {
    try {
      const [r, a] = await Promise.all([api.erasure(id), api.audit()]);
      setReply(r);
      setEvents(a.events.filter((e) => String(e.request_id) === id));
      setError(null);
      const req = r.result;
      if (req && ['CLEANUP_PENDING', 'COMPLETED'].includes(req.state)) setMarker(await api.token(req.token));
    } catch (e) {
      setError((e as Error).message);
    }
  }, [id]);
  useEffect(() => {
    if (ready) void load();
  }, [load, revision, ready]);

  const req = reply?.result ?? fallback ?? null;
  if (error && !req)
    return (
      <section className="card">
        <div className="banner red" role="alert">
          <AlertTriangle aria-hidden="true" />
          <span>
            <b>Cannot load request {id}.</b> {error}
          </span>
        </div>
      </section>
    );
  if (!req)
    return (
      <section className="card" aria-busy="true">
        <div className="skeleton" style={{ height: 22, width: '40%' }} />
        <div className="skeleton-grid">
          {[0, 1, 2, 3, 4].map((i) => (
            <div key={i} className="skeleton" style={{ height: 36, width: `${90 - i * 8}%`, animationDelay: `${i * 100}ms` }} />
          ))}
        </div>
      </section>
    );

  const model = erasureSteps(req);
  const { gone, kept } = goneAndKept(req);
  const keyGone = req.timestamps?.key_removed_at != null;
  const checks = events.filter((e) => e.event_type === 'CLEANUP_COMPLETED' || e.event_type === 'CLEANUP_CHECK_FAILED');
  const canCancel = ['REQUESTED', 'POSTPONED'].includes(req.state);

  const act = async (kind: 'cancel' | 'resume') => {
    setBusy(kind);
    try {
      const r = kind === 'cancel' ? await api.cancelErasure(id) : await api.resumeErasure(id);
      if (r.ok) toast.show('success', kind === 'cancel' ? `Request ${id} cancelled` : `Request ${id} resumed`, r.command);
      else toast.show('error', `${r.status}: ${r.message}`, r.command);
      await load();
    } catch (e) {
      toast.show('error', kind === 'cancel' ? 'Cancel failed' : 'Resume failed', (e as Error).message);
    } finally {
      setBusy(null);
    }
  };

  return (
    <section className={'card request-detail phase-' + model.phase} aria-labelledby="detail-title" aria-live="polite">
      <div className="detail-head">
        <div>
          <h2 id="detail-title">
            Request <span className="mono">{req.request_id}</span>
          </h2>
          <p className="faint mono small truncate" title={req.token}>
            token {req.token}
          </p>
        </div>
        <div className="detail-actions">
          <StateChip state={req.state} />
          {req.paused && (
            <button className="btn primary sm" onClick={() => void act('resume')} disabled={busy !== null}>
              <Play aria-hidden="true" /> {busy === 'resume' ? 'Resuming…' : 'Resume'}
            </button>
          )}
          {canCancel && (
            <button className="btn sm" onClick={() => void act('cancel')} disabled={busy !== null}>
              <XCircle aria-hidden="true" /> {busy === 'cancel' ? 'Cancelling…' : 'Cancel request'}
            </button>
          )}
        </div>
      </div>

      <PhaseBanner req={req} phase={model.phase} />

      <div className="detail-grid">
        <Stepper model={model} />
        <div className="detail-side">
          <div className={'key-card' + (keyGone ? ' gone' : '')} aria-label={keyGone ? 'Subject key removed' : 'Subject key present'}>
            <span className="key-icon" aria-hidden="true">
              <KeyRound />
              <span className="key-hex">{keyGone ? scramble(req.token) : ''}</span>
            </span>
            <span>
              <b>{req.key_removal_skipped ? 'No key (encryption off)' : keyGone ? 'Key removed' : 'Key present'}</b>
              <span className="faint small">
                {keyGone && req.timestamps?.key_removed_at ? formatTx(req.timestamps.key_removed_at as number) : 'one 32-byte file per subject'}
              </span>
            </span>
          </div>

          {checks.length > 0 && (
            <div className="filecheck">
              <h3>
                <FileSearch aria-hidden="true" /> File check
              </h3>
              {checks.map((e) => {
                const d = (e.details ?? {}) as Record<string, unknown>;
                const ok = e.event_type === 'CLEANUP_COMPLETED';
                return (
                  <p key={e.seq} className={ok ? 'ok' : 'bad'}>
                    <b>{ok ? `${d.hits ?? 0} hits` : `failed: ${String(d.reason ?? '')}`}</b>{' '}
                    <span className="faint">
                      {d.files_scanned !== undefined && `${d.files_scanned} files, ${d.entries_scanned} entries scanned`}
                      {d.attempt !== undefined && ` · attempt ${d.attempt}`} · seq {e.seq}
                    </span>
                  </p>
                );
              })}
            </div>
          )}

          {marker?.result?.status === 'ERASED' && (
            <dl className="marker">
              <dt>Erased marker (token-status)</dt>
              <div>
                <span>request_id</span>
                <span className="mono">{marker.result.request_id}</span>
              </div>
              <div>
                <span>state</span>
                <span className="mono">{marker.result.state}</span>
              </div>
              <div>
                <span>erased_at</span>
                <span className="mono">{marker.result.erased_at != null ? formatTx(marker.result.erased_at) : '—'}</span>
              </div>
              <div>
                <span>versions_erased</span>
                <span className="mono">{marker.result.versions_erased ?? '—'}</span>
              </div>
            </dl>
          )}
        </div>
      </div>

      <div className="gone-kept">
        <div>
          <h3>Gone</h3>
          {gone.length === 0 ? <p className="faint">Nothing yet.</p> : <ul>{gone.map((g) => <li key={g}>{g}</li>)}</ul>}
        </div>
        <div>
          <h3>Stays</h3>
          <ul>{kept.map((k) => <li key={k}>{k}</li>)}</ul>
        </div>
      </div>
    </section>
  );
}

function PhaseBanner({ req, phase }: { req: ErasureRequest; phase: string }) {
  if (phase === 'postponed')
    return (
      <div className="banner amber" role="status">
        <Hourglass aria-hidden="true" />
        <div>
          <b>Postponed. Reads still return the data.</b>
          <ul className="blockers">
            {req.blockers.map((b, i) => (
              <li key={i}>
                {b.reason === 'RETENTION_ACTIVE' ? (
                  <>
                    <span className="mono">RETENTION_ACTIVE</span> record <span className="mono">{b.record_id}</span> until{' '}
                    <b className="mono">{b.retention_until}</b>
                  </>
                ) : (
                  <>
                    <Lock aria-hidden="true" className="inline-icon" /> <span className="mono">HOLD_ACTIVE</span> hold{' '}
                    <span className="mono">{b.hold_id}</span> {(b as { scope?: string }).scope ?? ''}
                  </>
                )}
              </li>
            ))}
          </ul>
          <p>
            {req.recheck_day ? (
              <>
                Checked again on <b className="mono">{req.recheck_day}</b>
                {req.blockers.some((b) => b.reason === 'HOLD_ACTIVE') && ', and as soon as the hold is released'}.
              </>
            ) : (
              'Checked again as soon as the hold is released.'
            )}
          </p>
        </div>
      </div>
    );
  if (phase === 'paused')
    return (
      <div className="banner red" role="status">
        <ShieldAlert aria-hidden="true" />
        <span>
          <b>Access blocked, paused here (stop after the block).</b> Reads return ERASED and writes SUBJECT_ERASING. Resume
          runs steps 4 to 7.
        </span>
      </div>
    );
  if (phase === 'completed')
    return (
      <div className="banner teal" role="status">
        <CheckCircle2 aria-hidden="true" />
        <span>
          <b>Erasure completed.</b> Key removed, data files cleaned and checked with 0 hits. The external ID no longer
          resolves; token-status answers ERASED.
        </span>
      </div>
    );
  if (phase === 'cancelled')
    return (
      <div className="banner gray" role="status">
        <Ban aria-hidden="true" />
        <span>
          <b>Cancelled.</b> Nothing was erased; the subject reads and writes normally.
        </span>
      </div>
    );
  if (phase === 'attention')
    return (
      <div className="banner red" role="alert">
        <AlertTriangle aria-hidden="true" />
        <span>
          <b>NEEDS_ATTENTION:</b> the file check failed 10 times. Attempt {req.attempt}.
        </span>
      </div>
    );
  return (
    <div className="banner red" role="status">
      <ShieldAlert aria-hidden="true" />
      <span>
        <b>Erasing: access blocked.</b> Reads return ERASED and writes SUBJECT_ERASING.
      </span>
    </div>
  );
}

/** Scrambled hex shown where the key was: the token's characters, shuffled (decorative). */
function scramble(token: string): string {
  return token
    .slice(0, 16)
    .split('')
    .map((_, i, a) => a[(i * 7 + 3) % a.length])
    .join('');
}
