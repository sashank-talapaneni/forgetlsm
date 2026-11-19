import {
  ArrowRight,
  CalendarDays,
  CheckCircle2,
  Clock3,
  KeyRound,
  Layers,
  Link2,
  PauseCircle,
  ShieldCheck,
  Users,
} from 'lucide-react';
import type { ReactNode } from 'react';
import type { EngineState } from '../lib/api';
import { formatTx } from '../lib/dates';
import { lastChange, stateTone, summarizeRequests } from '../lib/summary';
import type { Connection } from '../lib/useEngine';
import { InfoTip } from '../components/InfoTip';

interface Props {
  engine: EngineState | null;
  connection: Connection;
}

const CONFIG_TEXT: Record<string, string> = {
  A: 'Encryption off · background cleanup',
  B: 'Encryption on · background cleanup',
  C: 'Encryption off · prioritized cleanup',
  D: 'Encryption on · prioritized cleanup',
};

function Stat({ icon, label, value, sub, tone }: { icon: ReactNode; label: string; value: ReactNode; sub?: ReactNode; tone?: string }) {
  return (
    <div className={'stat card' + (tone ? ' ' + tone : '')}>
      <div className="stat-head">
        <span className="stat-icon" aria-hidden="true">
          {icon}
        </span>
        <span className="stat-label">{label}</span>
      </div>
      <div className="stat-value">{value}</div>
      {sub && <div className="stat-sub">{sub}</div>}
    </div>
  );
}

function SkeletonStats() {
  return (
    <div className="stats" aria-busy="true" aria-label="Loading engine state">
      {[0, 1, 2, 3].map((i) => (
        <div className="stat card" key={i}>
          <div className="skeleton" style={{ height: 14, width: '50%' }} />
          <div className="skeleton" style={{ height: 30, width: '70%', marginTop: 14 }} />
          <div className="skeleton" style={{ height: 12, width: '80%', marginTop: 10 }} />
        </div>
      ))}
    </div>
  );
}

export function Overview({ engine, connection }: Props) {
  const s = engine ? summarizeRequests(engine.requests) : null;
  const recent = engine ? [...engine.requests].sort((a, b) => (lastChange(b) ?? 0) - (lastChange(a) ?? 0)).slice(0, 6) : [];

  return (
    <>
      <header className="hero card">
        <div className="hero-text">
          <span className="eyebrow">
            <ShieldCheck aria-hidden="true" /> Erasure-aware bitemporal storage
          </span>
          <h1>
            Every fact remembered.
            <br />
            Every subject forgettable.
          </h1>
          <p className="muted">
            ForgetLSM keeps a full bitemporal history of each record on RocksDB, and erases a subject on request: access
            blocked, key destroyed, data files cleaned and checked, every step in a hash-chained audit log.
          </p>
          <div className="hero-actions">
            <a className="btn primary" href="#/timeline">
              Open the record timeline <ArrowRight aria-hidden="true" />
            </a>
            <a className="btn" href="#/demo">
              Demo steps
            </a>
          </div>
        </div>
        <div className="hero-art" aria-hidden="true">
          {/* decorative strata: stacked transaction-time slices, no data */}
          {[0, 1, 2, 3, 4, 5].map((i) => (
            <span key={i} style={{ ['--i' as string]: i }} />
          ))}
        </div>
      </header>

      {!engine ? (
        <SkeletonStats />
      ) : (
        <div className="stats">
          <Stat
            icon={<CalendarDays />}
            label="Simulated day"
            value={<span className="mono">{engine.today ?? '—'}</span>}
            sub={engine.engine.clock === 'sim' ? 'Simulated clock (injected)' : 'Real clock'}
          />
          <Stat
            icon={<KeyRound />}
            label="Configuration"
            value={engine.engine.config}
            sub={CONFIG_TEXT[engine.engine.config]}
          />
          <Stat
            icon={<Clock3 />}
            label="Erasures pending"
            value={s!.inProgress + s!.postponed}
            sub={
              <>
                {s!.inProgress} in progress · {s!.postponed} postponed
              </>
            }
            tone={s!.postponed ? 'amber' : s!.inProgress ? 'red' : undefined}
          />
          <Stat
            icon={<CheckCircle2 />}
            label="Erasures completed"
            value={s!.completed}
            sub={s!.cancelled ? `${s!.cancelled} cancelled` : `${s!.total} ${s!.total === 1 ? 'request' : 'requests'} in total`}
            tone={s!.completed ? 'teal' : undefined}
          />
        </div>
      )}

      <div className="overview-grid">
        <section className="card" aria-labelledby="req-title">
          <div className="section-head">
            <h2 id="req-title">Erasure requests</h2>
            {engine && <span className="chip">{engine.requests.length}</span>}
          </div>
          {!engine ? (
            <div className="skeleton" style={{ height: 120 }} />
          ) : recent.length === 0 ? (
            <div className="empty">
              <PauseCircle aria-hidden="true" />
              <h3>No erasure requests yet</h3>
              <p>Requests appear here as soon as someone asks to erase a subject, with their state and blockers.</p>
            </div>
          ) : (
            <ul className="req-list">
              {recent.map((r) => {
                const t = lastChange(r);
                return (
                  <li key={r.request_id}>
                    <span className={'chip ' + stateTone(r.state)}>{r.state}</span>
                    <span className="mono truncate" title={r.request_id}>
                      {r.request_id}
                    </span>
                    <span className="faint truncate">
                      {r.state === 'POSTPONED' && r.recheck_day ? `recheck ${r.recheck_day}` : t ? formatTx(t).slice(0, 19) : ''}
                    </span>
                  </li>
                );
              })}
            </ul>
          )}
        </section>

        <section className="card" aria-labelledby="eng-title">
          <div className="section-head">
            <h2 id="eng-title">Engine</h2>
          </div>
          <dl className="facts">
            <div>
              <dt>
                <Link2 aria-hidden="true" /> Bridge
              </dt>
              <dd className={connection === 'connected' ? 'ok' : 'warn'}>
                {connection === 'connected' ? 'Connected' : connection === 'connecting' ? 'Connecting…' : 'Disconnected'}
              </dd>
            </div>
            <div>
              <dt>
                <Layers aria-hidden="true" /> Audit log events
              </dt>
              <dd className="mono">
                {engine ? engine.audit_last_seq : '—'}
                <InfoTip label="About the audit count" below>
                  Events in the hash-chained audit log, as read by the bridge. It reads the log once a second, so the count
                  can trail the latest command by a moment.
                </InfoTip>
              </dd>
            </div>
            <div>
              <dt>
                <Users aria-hidden="true" /> Subjects
              </dt>
              <dd className="faint">
                not reported{' '}
                <InfoTip label="Why the subject count is missing" below>
                  The engine has no command that lists or counts subjects, so there is no endpoint for it and the console
                  shows no number it cannot get from the engine. Adding one is an engine change, and the engine is frozen.
                </InfoTip>
              </dd>
            </div>
          </dl>
          {engine && (
            <div className="demo-progress" aria-label={`Demo progress: ${engine.demo.done} of 10 steps`}>
              <div className="demo-progress-head">
                <span>Demo</span>
                <span className="faint">
                  {engine.demo.done === 10 ? 'finished' : `step ${engine.demo.done} of 10`}
                </span>
              </div>
              <div className="segments">
                {Array.from({ length: 10 }, (_, i) => (
                  <span key={i} className={i < engine.demo.done ? 'done' : ''} />
                ))}
              </div>
            </div>
          )}
        </section>
      </div>
    </>
  );
}
