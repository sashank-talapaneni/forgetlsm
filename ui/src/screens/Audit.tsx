import { useCallback, useEffect, useState } from 'react';
import { AlertTriangle, CheckCircle2, FlaskConical, Link2, Link2Off, ScrollText, ShieldCheck } from 'lucide-react';
import { ChainStrip, short, type ChainVerdict } from '../components/ChainStrip';
import { useToast } from '../components/Toasts';
import { api, type AuditEvent, type EngineState, type Reply, type TamperResult, type VerifyResult } from '../lib/api';
import { formatTx } from '../lib/dates';

interface Props {
  engine: EngineState | null;
  revision: number;
  ready?: boolean;
}

const verdictOf = (r: Reply<VerifyResult>): ChainVerdict => ({
  ok: r.result?.ok ?? r.ok,
  outcome: r.result?.outcome ?? r.status,
  seq: r.result?.seq ?? null,
});

export function Audit({ revision, ready = true }: Props) {
  const toast = useToast();
  const [events, setEvents] = useState<AuditEvent[] | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [verify, setVerify] = useState<Reply<VerifyResult> | null>(null);
  const [verifiedCount, setVerifiedCount] = useState(0);
  const [sweep, setSweep] = useState(0);
  const [selected, setSelected] = useState<number | null>(null);
  const [tamper, setTamper] = useState<TamperResult | null>(null);
  const [busy, setBusy] = useState<'verify' | 'tamper' | null>(null);

  const load = useCallback(async () => {
    try {
      setEvents((await api.audit()).events);
      setError(null);
    } catch (e) {
      setError((e as Error).message);
    }
  }, []);
  useEffect(() => {
    if (ready) void load();
  }, [load, revision, ready]);

  const runVerify = async () => {
    setBusy('verify');
    try {
      const r = await api.verify();
      setEvents(r.events);
      setVerify(r.verify);
      setVerifiedCount(r.events.length);
      setSweep((s) => s + 1);
      const v = verdictOf(r.verify);
      if (v.ok) toast.show('success', 'Chain verified', r.verify.text);
      else toast.show('error', `${v.outcome} at seq ${v.seq}`, r.verify.text);
    } catch (e) {
      toast.show('error', 'Verify failed', (e as Error).message);
    } finally {
      setBusy(null);
    }
  };

  const runTamper = async () => {
    setBusy('tamper');
    try {
      const t = await api.tamper(selected ?? undefined);
      setTamper(t);
      toast.show('info', `Copy verified: ${t.after.text}`, 'The real log was not touched.');
    } catch (e) {
      toast.show('error', 'Tamper demo failed', (e as Error).message);
    } finally {
      setBusy(null);
    }
  };

  // A verdict only describes the events that existed when verify ran.
  const verdict = verify && events && verifiedCount === events.length ? verdictOf(verify) : null;
  const sel = events?.find((e) => e.seq === selected) ?? null;

  return (
    <>
      <header className="screen-head">
        <div>
          <h1>Audit chain</h1>
          <p className="muted">
            Every erasure step, hold and retention change, hash-chained from a genesis of 32 zero bytes. Verify recomputes
            the chain and compares it with the checkpoint.
          </p>
        </div>
        <div className="head-actions">
          <button className="btn primary" onClick={() => void runVerify()} disabled={busy !== null || !events?.length}>
            <ShieldCheck aria-hidden="true" className={busy === 'verify' ? 'spin' : undefined} />
            {busy === 'verify' ? 'Verifying…' : 'Verify'}
          </button>
          <button className="btn" onClick={() => void runTamper()} disabled={busy !== null || !events?.length}>
            <FlaskConical aria-hidden="true" />
            {busy === 'tamper' ? 'Running…' : selected ? `Tamper demo at #${selected}` : 'Tamper demo'}
          </button>
        </div>
      </header>

      {error && (
        <div className="banner red" role="alert">
          <AlertTriangle aria-hidden="true" />
          <span>
            <b>Cannot read the audit log.</b> {error}
          </span>
        </div>
      )}

      <section className="card chain-card" aria-labelledby="chain-title" aria-busy={events === null || undefined}>
        <div className="section-head">
          <h2 id="chain-title" className="card-title">
            Real log
          </h2>
          {events && <span className="chip">{events.length} events</span>}
          {verdict && <VerdictChip v={verdict} />}
          <span className="faint small push">Select an event to see it, or to tamper with a copy at that event.</span>
        </div>
        {events === null ? (
          <div className="chain-skeleton">
            {[0, 1, 2, 3, 4, 5].map((i) => (
              <div key={i} className="skeleton" style={{ animationDelay: `${i * 90}ms` }} />
            ))}
          </div>
        ) : events.length === 0 ? (
          <div className="empty compact-empty">
            <ScrollText aria-hidden="true" />
            <h3>The audit log is empty</h3>
            <p>Events appear here live: request an erasure, place a hold or change a retention date.</p>
          </div>
        ) : (
          <ChainStrip
            events={events}
            verdict={verdict}
            sweep={sweep}
            selected={selected}
            onSelect={(s) => setSelected((cur) => (cur === s ? null : s))}
            label="Audit events of the real log, oldest first"
          />
        )}
        {verify && (
          <p className={'verify-line ' + (verdictOf(verify).ok ? 'ok' : 'bad')} role="status">
            {verdictOf(verify).ok ? <CheckCircle2 aria-hidden="true" /> : <Link2Off aria-hidden="true" />}
            <span>
              <code>{verify.command}</code> → <b>{verify.text}</b>
              {!verdict && events && verifiedCount !== events.length && <span className="faint"> (new events since; verify again)</span>}
            </span>
          </p>
        )}
      </section>

      <div className="audit-grid">
        <section className="card" aria-labelledby="event-title">
          <h2 id="event-title" className="card-title">
            {sel ? `Event #${sel.seq}` : 'Event'}
          </h2>
          {!sel ? (
            <p className="faint">No event selected.</p>
          ) : sel.malformed ? (
            <pre className="raw">{sel.raw}</pre>
          ) : (
            <dl className="event-facts">
              <div>
                <dt>type</dt>
                <dd className="mono">{sel.event_type}</dd>
              </div>
              <div>
                <dt>real_time</dt>
                <dd className="mono">{sel.real_time !== undefined ? formatTx(sel.real_time) : '—'}</dd>
              </div>
              <div>
                <dt>request_id</dt>
                <dd className="mono">{String(sel.request_id ?? 0)}</dd>
              </div>
              <div>
                <dt>token</dt>
                <dd className="mono truncate">{sel.token}</dd>
              </div>
              <div>
                <dt>details</dt>
                <dd className="mono truncate" title={JSON.stringify(sel.details)}>
                  {JSON.stringify(sel.details)}
                </dd>
              </div>
              <div>
                <dt>prev_hash</dt>
                <dd className="mono hash">{sel.prev_hash}</dd>
              </div>
              <div>
                <dt>hash</dt>
                <dd className="mono hash">{sel.hash}</dd>
              </div>
            </dl>
          )}
        </section>

        <section className="card" aria-labelledby="tamper-title">
          <h2 id="tamper-title" className="card-title">
            Tamper demo (on a copy)
          </h2>
          {!tamper ? (
            <p className="muted">
              Copies the log to a temporary folder, verifies the copy, changes one byte of one event there and verifies
              again. The real log is only read. {selected ? `It will edit event #${selected}.` : 'Select an event to choose which one; default: the middle event.'}
            </p>
          ) : (
            <TamperPanel t={tamper} events={events ?? []} />
          )}
        </section>
      </div>
    </>
  );
}

function VerdictChip({ v }: { v: ChainVerdict }) {
  return v.ok ? (
    <span className="chip teal">
      <Link2 aria-hidden="true" /> chain intact
    </span>
  ) : (
    <span className="chip red">
      <Link2Off aria-hidden="true" /> {v.outcome} at #{v.seq}
    </span>
  );
}

function TamperPanel({ t, events }: { t: TamperResult; events: AuditEvent[] }) {
  const copyEvents = events.filter((e) => e.seq <= t.events);
  const unchanged = t.real_log_sha256.before === t.real_log_sha256.after;
  return (
    <div className="tamper">
      <ol className="tamper-steps">
        <li>
          Copied the log ({t.events} events) to <code>{t.copy}</code> (deleted afterwards).
        </li>
        <li>
          Verify the copy: <b className={t.before.ok ? 'ok' : 'bad'}>{t.before.text}</b>
        </li>
        <li>In the copy, {t.change}.</li>
        <li>
          Verify the copy again: <b className={t.after.ok ? 'ok' : 'bad'}>{t.after.text}</b>
        </li>
      </ol>
      <ChainStrip events={copyEvents} verdict={verdictOf(t.after)} label="Audit events of the tampered copy" compact />
      <p className={'small ' + (unchanged ? 'ok' : 'bad')}>
        {unchanged ? <CheckCircle2 aria-hidden="true" className="inline-icon" /> : <AlertTriangle aria-hidden="true" className="inline-icon" />}{' '}
        Real log {unchanged ? 'unchanged' : 'changed during the demo (new events were appended)'}: sha256{' '}
        <span className="mono">{short(t.real_log_sha256.before ?? '')}…</span> before,{' '}
        <span className="mono">{short(t.real_log_sha256.after ?? '')}…</span> after.
      </p>
    </div>
  );
}
