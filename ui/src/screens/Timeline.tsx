import { useCallback, useEffect, useRef, useState, type FormEvent } from 'react';
import { AsOfControl, type AsOf, type FieldErrors } from '../components/AsOfControl';
import { BitemporalGrid } from '../components/BitemporalGrid';
import { CliOutput } from '../components/CliOutput';
import {
  api,
  ApiError,
  isSubjectQuery,
  payloadField,
  payloadLabel,
  type EngineState,
  type ErasureRequest,
  type Reply,
  type Subject,
  type SubjectQuery,
  type Version,
} from '../lib/api';
import { checkExternalId, formatTx, MICROS_PER_DAY, toDay } from '../lib/dates';
import { layoutVersions } from '../lib/geometry';

interface Props {
  engine: EngineState | null;
  revision: number;
}

type Loaded =
  | { kind: 'ok'; data: SubjectQuery }
  | { kind: 'unreadable'; reply: Reply<Subject> } // ERASED or NOT_FOUND
  | { kind: 'error'; message: string };

const ACTIVE_STATES = new Set(['REQUESTED', 'POSTPONED', 'AUTHORIZED', 'ACCESS_BLOCKED', 'KEY_REMOVED', 'CLEANUP_PENDING']);

const TOKENS_KEY = 'forgetlsm.tokens';
function loadTokens(): Record<string, string> {
  try {
    return JSON.parse(sessionStorage.getItem(TOKENS_KEY) ?? '{}') as Record<string, string>;
  } catch {
    return {};
  }
}
function saveTokens(t: Record<string, string>) {
  try {
    sessionStorage.setItem(TOKENS_KEY, JSON.stringify(t));
  } catch {
    /* storage unavailable: the banner just cannot link the request */
  }
}

export function Timeline({ engine, revision }: Props) {
  const [extInput, setExtInput] = useState('S000001');
  const [extError, setExtError] = useState<string | null>(null);
  const [ext, setExt] = useState('S000001');
  const [loaded, setLoaded] = useState<Loaded | null>(null);
  const [asOf, setAsOf] = useState<AsOf | null>(null);
  const [answers, setAnswers] = useState<Record<string, Reply<{ versions: Version[] }>>>({});
  const [serverErrors, setServerErrors] = useState<FieldErrors>({});
  const [busy, setBusy] = useState(false);
  // The token of each subject last seen readable, to recognise its erasure request after
  // the tombstone, when the external ID no longer resolves. Kept for this browser tab only.
  const tokens = useRef<Record<string, string>>(loadTokens());

  const load = useCallback(async (id: string) => {
    try {
      const r = await api.subject(id);
      if (isSubjectQuery(r)) {
        if (r.subject.result) {
          tokens.current[id] = r.subject.result.token;
          saveTokens(tokens.current);
        }
        setLoaded({ kind: 'ok', data: r });
      } else {
        setLoaded({ kind: 'unreadable', reply: r });
      }
    } catch (e) {
      setLoaded({ kind: 'error', message: (e as Error).message });
    }
  }, []);

  const read = useCallback(
    async (q: AsOf, data: SubjectQuery | null) => {
      if (!data) return;
      setBusy(true);
      setServerErrors({});
      const out: Record<string, Reply<{ versions: Version[] }>> = {};
      try {
        for (const rec of data.records) {
          out[rec.record.record_id] = await api.asOf(ext, rec.record.record_id, q.v, q.k);
        }
        setAnswers(out);
        setAsOf(q);
      } catch (e) {
        if (e instanceof ApiError && (e.field === 'v' || e.field === 'k')) {
          setServerErrors({ [e.field]: e.message });
        } else {
          setLoaded({ kind: 'error', message: (e as Error).message });
        }
      } finally {
        setBusy(false);
      }
    },
    [ext],
  );

  // Load on subject change and whenever the engine reports a change.
  useEffect(() => {
    void load(ext);
  }, [ext, revision, load]);

  // Keep the as-of answers current too.
  const data = loaded?.kind === 'ok' ? loaded.data : null;
  useEffect(() => {
    if (asOf && data) void read(asOf, data);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [data]);

  const showSubject = (ev: FormEvent) => {
    ev.preventDefault();
    const err = checkExternalId(extInput);
    setExtError(err);
    if (err) return;
    setAsOf(null);
    setAnswers({});
    setExt(extInput.trim());
  };

  const token = tokens.current[ext];
  const request: ErasureRequest | undefined = token
    ? [...(engine?.requests ?? [])].reverse().find((r) => r.token === token)
    : undefined;
  const today = engine?.today ?? '2027-01-01';

  return (
    <>
      <header className="screen-head">
        <h1>Record timeline</h1>
        <p className="lede">Every version of every record of one subject.</p>
      </header>

      <section className="card controls">
        <form className="subject-form" onSubmit={showSubject} noValidate aria-label="Choose a subject">
          <div className={'field' + (extError ? ' invalid' : '')}>
            <label htmlFor="ext">Subject ID</label>
            <input
              id="ext"
              className="mono"
              value={extInput}
              autoComplete="off"
              aria-invalid={extError ? true : undefined}
              aria-describedby={extError ? 'ext-err' : undefined}
              onChange={(e) => setExtInput(e.target.value)}
            />
            {extError && (
              <span id="ext-err" className="error" role="alert">
                {extError}
              </span>
            )}
          </div>
          <button type="submit">Show</button>
        </form>
        {data && data.records.length > 0 && (
          <AsOfControl
            key={ext}
            initial={asOf ?? { v: today, k: today }}
            busy={busy}
            serverErrors={serverErrors}
            onSubmit={(q) => void read(q, data)}
            onClear={() => {
              setAsOf(null);
              setAnswers({});
            }}
          />
        )}
      </section>

      {request && <RequestBanner request={request} />}

      {loaded === null && <p className="muted">Loading {ext}…</p>}
      {loaded?.kind === 'error' && (
        <div className="banner red" role="alert">
          <b>Cannot load {ext}.</b> {loaded.message}
        </div>
      )}
      {loaded?.kind === 'unreadable' && <Unreadable ext={ext} reply={loaded.reply} request={request} />}
      {data && data.records.length === 0 && <p className="muted">{ext} has no records.</p>}
      {data && (
        <Legend />
      )}
      {data &&
        data.records.map(({ record, history }) => {
          const versions = history.result?.versions ?? [];
          const holds = (data.subject.result?.holds ?? []).filter(
            (h) => h.active && (h.scope === 'SUBJECT' || h.record_id === record.record_id),
          );
          const answer = answers[record.record_id];
          const hits = new Set((answer?.ok ? answer.result?.versions ?? [] : []).map((v) => v.version_id));
          const field = versions.length ? payloadField(versions[0].payload) : null;
          return (
            <section className="card record" key={record.record_id} aria-labelledby={`rec-${record.record_id}`}>
              <div className="record-head">
                <h2 id={`rec-${record.record_id}`}>
                  {field ? `${field} ` : 'Record '}
                  <span className="mono id">{record.record_id}</span>
                </h2>
                <div className="chips">
                  <span className={'chip ' + (toDay(today)! < toDay(record.retention_until)! ? 'amber' : '')}>
                    retention until {record.retention_until}
                  </span>
                  {holds.map((h) => (
                    <span className="chip amber" key={h.hold_id}>
                      {h.scope} hold {h.hold_id}
                    </span>
                  ))}
                </div>
              </div>
              {!history.ok ? (
                <div className="banner red" role="status">
                  <b>{history.status}</b> {history.message}
                </div>
              ) : (
                <>
                  <BitemporalGrid
                    versions={versions}
                    highlight={hits}
                    asOf={asOf ? { v: asOf.v, kUs: toDay(asOf.k)! * MICROS_PER_DAY } : null}
                    label={`Versions of record ${record.record_id}`}
                  />
                  {answer && <Answer reply={answer} asOf={asOf!} versions={versions} />}
                  <VersionTable versions={versions} hits={hits} />
                </>
              )}
            </section>
          );
        })}
    </>
  );
}

function Legend() {
  return (
    <ul className="legend" aria-label="Legend">
      <li>
        <span className="sw current" /> current version (transaction time still open)
      </li>
      <li>
        <span className="sw superseded" /> superseded by a later commit
      </li>
      <li>
        <span className="sw hit" /> returned by the as-of read
      </li>
      <li>
        <span className="sw edges" /> solid edge = start, included; dashed edge = end, excluded
      </li>
    </ul>
  );
}

function Answer({ reply, asOf, versions }: { reply: Reply<{ versions: Version[] }>; asOf: AsOf; versions: Version[] }) {
  const got = reply.ok ? reply.result?.versions ?? [] : [];
  const ordinal = (id: string) => layoutVersions(versions).rects.find((r) => r.version.version_id === id)?.ordinal;
  return (
    <div className={'answer ' + (!reply.ok ? 'red' : got.length ? 'teal' : 'gray')} role="status">
      <div className="answer-main">
        {!reply.ok ? (
          <b>{reply.status}</b>
        ) : got.length ? (
          got.map((v) => (
            <b key={v.version_id}>
              {payloadLabel(v.payload)} <span className="muted">from version #{ordinal(v.version_id)}</span>
            </b>
          ))
        ) : (
          <b>No version</b>
        )}
        <span>
          valid day {asOf.v}, as known at the start of {asOf.k}
        </span>
      </div>
      <CliOutput command={reply.command} text={reply.text} rc={reply.rc} />
    </div>
  );
}

function VersionTable({ versions, hits }: { versions: Version[]; hits: ReadonlySet<string> }) {
  const rects = layoutVersions(versions).rects;
  return (
    <table className="versions">
      <caption className="sr-only">Versions, oldest commit first</caption>
      <thead>
        <tr>
          <th scope="col">#</th>
          <th scope="col">Valid [start, end)</th>
          <th scope="col">Recorded [start, end)</th>
          <th scope="col">Status</th>
          <th scope="col">Value</th>
        </tr>
      </thead>
      <tbody>
        {rects.map(({ version: v, ordinal, superseded }) => (
          <tr key={v.version_id} className={hits.has(v.version_id) ? 'hit' : superseded ? 'superseded' : ''}>
            <td>
              <b>#{ordinal}</b>
              <div className="mono id small-id">{v.version_id}</div>
            </td>
            <td className="mono nowrap">
              [{v.valid_start}, {v.valid_end ?? 'open'})
            </td>
            <td className="mono tx">
              [{formatTx(v.tx_start)},<br />
              &nbsp;{v.tx_end === null ? 'open' : formatTx(v.tx_end)})
            </td>
            <td>
              {superseded ? 'superseded' : 'current'}
              {hits.has(v.version_id) && <div className="returned">returned by the read</div>}
            </td>
            <td>
              <b>{payloadLabel(v.payload)}</b>
            </td>
          </tr>
        ))}
      </tbody>
    </table>
  );
}

function RequestBanner({ request }: { request: ErasureRequest }) {
  const tone = request.state === 'POSTPONED' ? 'amber' : request.state === 'CANCELLED' ? 'gray' : 'red';
  const active = ACTIVE_STATES.has(request.state);
  return (
    <div className={'banner ' + tone} role="status">
      <b>
        Erasure request <span className="mono">{request.request_id}</span>: {request.state}
      </b>
      {request.state === 'POSTPONED' && (
        <span>
          {' '}
          Blocked by{' '}
          {request.blockers
            .map((b) =>
              b.reason === 'RETENTION_ACTIVE'
                ? `retention of record ${b.record_id} until ${b.retention_until}`
                : `${b.reason}${b.hold_id ? ` (hold ${b.hold_id})` : ''}`,
            )
            .join('; ')}
          . Checked again on {request.recheck_day}; reads still return the data.
        </span>
      )}
      {request.state === 'ACCESS_BLOCKED' && request.paused && <span> Paused after the block (stop-after).</span>}
      {active && request.state !== 'POSTPONED' && <span> Reads of this subject return ERASED.</span>}
    </div>
  );
}

function Unreadable({ ext, reply, request }: { ext: string; reply: Reply<Subject>; request?: ErasureRequest }) {
  const erased = reply.status === 'ERASED' || (reply.status === 'NOT_FOUND' && request !== undefined);
  return (
    <section className={'card unreadable ' + (erased ? 'red' : 'gray')} aria-live="polite">
      <div className="erased-plot" aria-hidden="true">
        <span>{erased ? 'ERASED' : 'NOT FOUND'}</span>
      </div>
      <div>
        <h2>
          {reply.status === 'ERASED'
            ? `${ext}: access blocked`
            : erased
              ? `${ext}: erased, the ID no longer resolves`
              : `${ext}: no such subject`}
        </h2>
        <p>
          {reply.status === 'ERASED'
            ? 'Every read of this subject now returns ERASED. The engine shows no versions and no values.'
            : erased
              ? 'After the tombstone the external ID no longer resolves, so reads by ID return NOT_FOUND. Only token-status still answers ERASED.'
              : 'The engine has no subject with this ID. If it was erased, the ID no longer resolves; token-status answers ERASED for its token.'}
        </p>
        <CliOutput command={reply.command} text={reply.text} rc={reply.rc} />
      </div>
    </section>
  );
}
