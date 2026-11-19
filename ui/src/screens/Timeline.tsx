import { useCallback, useEffect, useMemo, useRef, useState, type FormEvent } from 'react';
import { AlertTriangle, Ban, CalendarClock, CheckCircle2, Hourglass, LayoutGrid, Lock, Search, SearchX, ShieldAlert } from 'lucide-react';
import { AsOfControl, type AsOf, type FieldErrors } from '../components/AsOfControl';
import { BitemporalGrid } from '../components/BitemporalGrid';
import { InfoTip } from '../components/InfoTip';
import { useToast } from '../components/Toasts';
import {
  api,
  ApiError,
  isSubjectQuery,
  payloadField,
  payloadLabel,
  type EngineState,
  type ErasureRequest,
  type RecordInfo,
  type Reply,
  type Subject,
  type SubjectQuery,
  type Version,
} from '../lib/api';
import { checkExternalId, formatTx, MICROS_PER_DAY, toDay } from '../lib/dates';
import { layoutVersions } from '../lib/geometry';
import { stateTone } from '../lib/summary';

interface Props {
  engine: EngineState | null;
  revision: number;
  /** False until the event socket has connected (or failed): the first load waits, so its
   *  commands reach the engine terminal once instead of being missed or run twice. */
  ready?: boolean;
}

type Loaded =
  | { kind: 'ok'; data: SubjectQuery }
  | { kind: 'unreadable'; reply: Reply<Subject> } // ERASED or NOT_FOUND
  | { kind: 'error'; message: string };

type Answer = Reply<{ versions: Version[] }>;

const ALL = '__all__';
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

/**
 * The as-of read for every record at once (ADR-26 item 5): the reads run in parallel; a
 * 400 from the bridge rejects with the field it names.
 */
export async function readAllAsOf(
  ext: string,
  records: string[],
  q: AsOf,
  read: typeof api.asOf = api.asOf,
): Promise<Record<string, Answer>> {
  const replies = await Promise.all(records.map((r) => read(ext, r, q.v, q.k)));
  return Object.fromEntries(records.map((r, i) => [r, replies[i]]));
}

const AXIS_HELP =
  'Each band on the transaction axis is the gap between two commits of this record, drawn at equal height, so commits on the same day stay apart and in order. Heights are not proportional to time; the labels give the real commit times.';

export function Timeline({ engine, revision, ready = true }: Props) {
  const toast = useToast();
  const [extInput, setExtInput] = useState('S000001');
  const [extError, setExtError] = useState<string | null>(null);
  const [ext, setExt] = useState('S000001');
  const [loaded, setLoaded] = useState<Loaded | null>(null);
  const [asOf, setAsOf] = useState<AsOf | null>(null);
  const [answers, setAnswers] = useState<Record<string, Answer>>({});
  const [serverErrors, setServerErrors] = useState<FieldErrors>({});
  const [busy, setBusy] = useState(false);
  const [tab, setTab] = useState<string | null>(null);
  const [fresh, setFresh] = useState<Set<string>>(new Set());
  // Versions seen per subject, so new ones can flash when they arrive.
  const seen = useRef<Record<string, Set<string>>>({});
  // Token of each subject last seen readable: after the tombstone the ID no longer
  // resolves, and the token is how its erasure request is recognised (this tab only).
  const tokens = useRef<Record<string, string>>(loadTokens());

  const load = useCallback(async (id: string) => {
    try {
      const r = await api.subject(id);
      if (isSubjectQuery(r)) {
        if (r.subject.result) {
          tokens.current[id] = r.subject.result.token;
          saveTokens(tokens.current);
        }
        const ids = r.records.flatMap((x) => (x.history.result?.versions ?? []).map((v) => v.version_id));
        const before = seen.current[id];
        setFresh(before ? new Set(ids.filter((v) => !before.has(v))) : new Set());
        seen.current[id] = new Set(ids);
        setLoaded({ kind: 'ok', data: r });
      } else {
        setLoaded({ kind: 'unreadable', reply: r });
      }
    } catch (e) {
      setLoaded({ kind: 'error', message: (e as Error).message });
    }
  }, []);

  const read = useCallback(
    async (q: AsOf, data: SubjectQuery | null, quiet = false) => {
      if (!data) return;
      setBusy(true);
      setServerErrors({});
      try {
        setAnswers(await readAllAsOf(ext, data.records.map((r) => r.record.record_id), q));
        setAsOf(q);
      } catch (e) {
        if (e instanceof ApiError && (e.field === 'v' || e.field === 'k')) {
          setServerErrors({ [e.field]: e.message });
        } else if (!quiet) {
          toast.show('error', 'The as-of read failed', (e as Error).message);
        }
      } finally {
        setBusy(false);
      }
    },
    [ext, toast],
  );

  useEffect(() => {
    if (ready) void load(ext);
  }, [ext, revision, load, ready]);

  const data = loaded?.kind === 'ok' ? loaded.data : null;
  useEffect(() => {
    if (asOf && data) void read(asOf, data, true);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [data]);

  // Keep a valid tab: the first record by default.
  const recordIds = useMemo(() => data?.records.map((r) => r.record.record_id) ?? [], [data]);
  useEffect(() => {
    if (!recordIds.length) return;
    if (tab === null || (tab !== ALL && !recordIds.includes(tab))) setTab(recordIds[0]);
  }, [recordIds, tab]);

  const showSubject = (ev: FormEvent) => {
    ev.preventDefault();
    const err = checkExternalId(extInput);
    setExtError(err);
    if (err) return;
    const next = extInput.trim();
    if (next !== ext) {
      setLoaded(null);
      setAsOf(null);
      setAnswers({});
      setTab(null);
      setExt(next);
    } else {
      void load(next);
    }
  };

  const token = tokens.current[ext];
  const request: ErasureRequest | undefined = token
    ? [...(engine?.requests ?? [])].reverse().find((r) => r.token === token)
    : undefined;
  const today = engine?.today ?? '2027-01-01';
  const holdsFor = (rec: RecordInfo) =>
    (data?.subject.result?.holds ?? []).filter(
      (h) => h.active && (h.scope === 'SUBJECT' || h.record_id === rec.record_id),
    );

  return (
    <>
      <header className="screen-head">
        <div>
          <h1>Record timeline</h1>
          <p className="muted">Every version of every record of one subject, in valid time and transaction time.</p>
        </div>
        <form className="subject-form" onSubmit={showSubject} noValidate aria-label="Choose a subject">
          <div className={'field' + (extError ? ' invalid' : '')}>
            <label htmlFor="ext">Subject ID</label>
            <input
              id="ext"
              value={extInput}
              autoComplete="off"
              spellCheck={false}
              aria-invalid={extError ? true : undefined}
              aria-describedby={extError ? 'ext-err' : undefined}
              onChange={(e) => setExtInput(e.target.value)}
            />
            {extError && (
              <span id="ext-err" className="error" role="alert">
                <AlertTriangle aria-hidden="true" />
                {extError}
              </span>
            )}
          </div>
          <button type="submit" className="btn">
            <Search aria-hidden="true" /> Show
          </button>
        </form>
      </header>

      {request && <RequestBanner request={request} />}

      {loaded === null && <TimelineSkeleton />}
      {loaded?.kind === 'error' && (
        <div className="banner red" role="alert">
          <AlertTriangle aria-hidden="true" />
          <span>
            <b>Cannot load {ext}.</b> {loaded.message}
          </span>
        </div>
      )}
      {loaded?.kind === 'unreadable' && <Unreadable ext={ext} reply={loaded.reply} request={request} />}
      {data && data.records.length === 0 && (
        <section className="card empty">
          <SearchX aria-hidden="true" />
          <h3>{ext} has no records yet</h3>
          <p>
            Insert a record for this subject on the <a href="#/records">Records</a> screen (or with the CLI) and it appears here.
          </p>
        </section>
      )}

      {data && data.records.length > 0 && (
        <>
          <section className="card asof-card" aria-label="As-of read">
            <AsOfControl
              key={ext}
              initial={asOf ?? { v: today, k: today }}
              busy={busy}
              serverErrors={serverErrors}
              onSubmit={(q) => void read(q, data)}
              onClear={
                asOf
                  ? () => {
                      setAsOf(null);
                      setAnswers({});
                    }
                  : undefined
              }
            />
          </section>

          {data.records.length > 1 && (
            <div className="tabs" role="tablist" aria-label="Records">
              {data.records.map(({ record, history }) => {
                const vs = history.result?.versions ?? [];
                const f = vs.length ? payloadField(vs[0].payload) : null;
                return (
                  <button
                    key={record.record_id}
                    role="tab"
                    className="tab"
                    id={`tab-${record.record_id}`}
                    aria-selected={tab === record.record_id}
                    aria-controls="record-panel"
                    onClick={() => setTab(record.record_id)}
                    title={`Record ${record.record_id}`}
                  >
                    <span className="truncate tab-name">{f ?? `Record …${record.record_id.slice(-4)}`}</span>
                    <span className="count">{vs.length}</span>
                    {holdsFor(record).length > 0 && <Lock aria-label="on hold" className="tab-lock" />}
                  </button>
                );
              })}
              <button
                role="tab"
                className="tab"
                aria-selected={tab === ALL}
                aria-controls="record-panel"
                onClick={() => setTab(ALL)}
              >
                <LayoutGrid aria-hidden="true" width={15} height={15} /> All records
              </button>
            </div>
          )}

          <div
            id="record-panel"
            role={data.records.length > 1 ? 'tabpanel' : undefined}
            className="screen-enter"
            key={tab ?? ''}
          >
            {tab === ALL ? (
              <div className="record-wall">
                {data.records.map(({ record, history }) => (
                  <RecordCard
                    key={record.record_id}
                    record={record}
                    history={history}
                    holds={holdsFor(record).map((h) => `${h.scope} hold`)}
                    answer={answers[record.record_id]}
                    asOf={asOf}
                    today={today}
                    fresh={fresh}
                    compact
                    onOpen={() => setTab(record.record_id)}
                  />
                ))}
              </div>
            ) : (
              data.records
                .filter(({ record }) => record.record_id === (tab ?? recordIds[0]))
                .map(({ record, history }) => (
                  <RecordCard
                    key={record.record_id}
                    record={record}
                    history={history}
                    holds={holdsFor(record).map((h) => `${h.scope} hold ${h.hold_id}`)}
                    answer={answers[record.record_id]}
                    asOf={asOf}
                    today={today}
                    fresh={fresh}
                  />
                ))
            )}
          </div>
        </>
      )}
    </>
  );
}

interface CardProps {
  record: RecordInfo;
  history: Reply<{ versions: Version[] }>;
  holds: string[];
  answer?: Answer;
  asOf: AsOf | null;
  today: string;
  fresh: ReadonlySet<string>;
  compact?: boolean;
  onOpen?: () => void;
}

function RecordCard({ record, history, holds, answer, asOf, today, fresh, compact, onOpen }: CardProps) {
  const versions = history.result?.versions ?? [];
  const hits = new Set((answer?.ok ? answer.result?.versions ?? [] : []).map((v) => v.version_id));
  const field = versions.length ? payloadField(versions[0].payload) : null;
  const retained = toDay(today)! < toDay(record.retention_until)!;
  return (
    <section className={'card record' + (compact ? ' compact' : '')} aria-labelledby={`rec-${record.record_id}`}>
      <div className="record-head">
        <h2 id={`rec-${record.record_id}`} className="truncate">
          {onOpen ? (
            <button className="linklike" onClick={onOpen}>
              {field ?? 'Record'}
            </button>
          ) : (
            field ?? 'Record'
          )}{' '}
          <span className="mono id" title={record.record_id}>
            {record.record_id}
          </span>
        </h2>
        <div className="chips">
          <span className={'chip' + (retained ? ' amber' : '')} title="Retention: erasure waits until this day">
            <CalendarClock aria-hidden="true" /> retention {record.retention_until}
          </span>
          {holds.map((h) => (
            <span className="chip amber" key={h}>
              <Lock aria-hidden="true" /> {h}
            </span>
          ))}
          {!compact && <InfoTip label="About the transaction axis">{AXIS_HELP}</InfoTip>}
        </div>
      </div>
      {!history.ok ? (
        <div className="banner red" role="status">
          <Ban aria-hidden="true" />
          <span>
            <b>{history.status}</b> {history.message}
          </span>
        </div>
      ) : (
        <>
          <BitemporalGrid
            versions={versions}
            highlight={hits}
            asOf={asOf ? { v: asOf.v, kUs: toDay(asOf.k)! * MICROS_PER_DAY } : null}
            label={`Versions of record ${record.record_id}`}
            compact={compact}
            fresh={fresh}
          />
          {!compact && (
            <div className="grid-foot">
              <Legend />
            </div>
          )}
          {answer && asOf && <AnswerStrip reply={answer} asOf={asOf} versions={versions} />}
          {!compact && <VersionTable versions={versions} hits={hits} fresh={fresh} />}
        </>
      )}
    </section>
  );
}

function Legend() {
  return (
    <ul className="legend" aria-label="Legend">
      <li>
        <span className="sw current" /> current
      </li>
      <li>
        <span className="sw superseded" /> superseded
      </li>
      <li>
        <span className="sw hit" /> returned by the read
      </li>
      <li>
        <span className="sw edges" /> start included · end excluded
      </li>
    </ul>
  );
}

function AnswerStrip({ reply, asOf, versions }: { reply: Answer; asOf: AsOf; versions: Version[] }) {
  const got = reply.ok ? reply.result?.versions ?? [] : [];
  const ordinal = (id: string) => layoutVersions(versions).rects.find((r) => r.version.version_id === id)?.ordinal;
  return (
    <div className={'answer ' + (!reply.ok ? 'red' : got.length ? 'teal' : 'gray')} role="status">
      <span className="answer-q">
        v <b className="mono">{asOf.v}</b> · k <b className="mono">{asOf.k}</b>
      </span>
      <span className="answer-a truncate">
        {!reply.ok ? (
          <b>{reply.status}</b>
        ) : got.length ? (
          got.map((v) => (
            <span key={v.version_id} title={v.payload}>
              <b>{payloadLabel(v.payload)}</b> <span className="muted">from version #{ordinal(v.version_id)}</span>
            </span>
          ))
        ) : (
          <b>No version known then</b>
        )}
      </span>
    </div>
  );
}

function VersionTable({
  versions,
  hits,
  fresh,
}: {
  versions: Version[];
  hits: ReadonlySet<string>;
  fresh: ReadonlySet<string>;
}) {
  const rects = layoutVersions(versions).rects;
  return (
    <div className="table-wrap">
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
            <tr
              key={v.version_id}
              className={[hits.has(v.version_id) ? 'hit' : '', superseded ? 'superseded' : '', fresh.has(v.version_id) ? 'fresh' : '']
                .filter(Boolean)
                .join(' ')}
            >
              <td>
                <b>#{ordinal}</b>
                <div className="mono faint small-id" title={v.version_id}>
                  {v.version_id}
                </div>
              </td>
              <td className="mono nowrap">
                [{v.valid_start}, {v.valid_end ?? 'open'})
              </td>
              <td className="mono nowrap tx">
                [{formatTx(v.tx_start)}, {v.tx_end === null ? 'open' : formatTx(v.tx_end)})
              </td>
              <td className="nowrap">
                <span className={'chip ' + (superseded ? '' : 'teal')}>{superseded ? 'superseded' : 'current'}</span>
                {hits.has(v.version_id) && <span className="returned">returned</span>}
              </td>
              <td className="value">
                <span className="truncate" title={v.payload}>
                  {payloadLabel(v.payload)}
                </span>
              </td>
            </tr>
          ))}
        </tbody>
      </table>
    </div>
  );
}

function RequestBanner({ request }: { request: ErasureRequest }) {
  const tone = stateTone(request.state);
  const Icon = request.state === 'POSTPONED' ? Hourglass : request.state === 'COMPLETED' ? CheckCircle2 : ShieldAlert;
  return (
    <div className={'banner ' + (tone === '' ? 'gray' : tone)} role="status">
      <Icon aria-hidden="true" />
      <span>
        <b>
          Erasure request <span className="mono">{request.request_id}</span>: {request.state}.
        </b>{' '}
        {request.state === 'POSTPONED' && (
          <>
            Blocked by{' '}
            {request.blockers
              .map((b) =>
                b.reason === 'RETENTION_ACTIVE'
                  ? `retention of record ${b.record_id} until ${b.retention_until}`
                  : `${b.reason}${b.hold_id ? ` (hold ${b.hold_id})` : ''}`,
              )
              .join('; ')}
            . Checked again on {request.recheck_day}; reads still return the data.
          </>
        )}
        {request.state === 'ACCESS_BLOCKED' && request.paused && 'Paused after the block (stop-after). '}
        {!['POSTPONED', 'CANCELLED', 'COMPLETED'].includes(request.state) && 'Reads of this subject return ERASED.'}
        {request.state === 'COMPLETED' && 'Erasure completed: key removed, data files cleaned and checked with 0 hits.'}
      </span>
    </div>
  );
}

function Unreadable({ ext, reply, request }: { ext: string; reply: Reply<Subject>; request?: ErasureRequest }) {
  const erased = reply.status === 'ERASED' || (reply.status === 'NOT_FOUND' && request !== undefined);
  // A finished erasure is a success (teal, check); red is for blocked access only (ADR-27 item 7b).
  const done = reply.status === 'NOT_FOUND' && request?.state === 'COMPLETED';
  const tone = done ? 'teal' : erased ? 'red' : 'gray';
  return (
    <section className={'card unreadable ' + tone} aria-live="polite">
      <div className="erased-plot" aria-hidden="true">
        {done ? <CheckCircle2 /> : erased ? <ShieldAlert /> : <SearchX />}
        <span>{done ? 'ERASED' : erased ? (reply.status === 'ERASED' ? 'BLOCKED' : 'ERASED') : 'NOT FOUND'}</span>
      </div>
      <div className="unreadable-text">
        <h2>
          {reply.status === 'ERASED'
            ? `${ext}: access blocked`
            : erased
              ? `${ext}: erased, the ID no longer resolves`
              : `No subject ${ext}`}
        </h2>
        <p className="muted">
          {reply.status === 'ERASED'
            ? 'Every read of this subject now returns ERASED. The engine shows no versions and no values.'
            : erased
              ? 'After the tombstone the external ID no longer resolves, so reads by ID return NOT_FOUND. Only token-status still answers ERASED.'
              : 'The engine has no subject with this ID. If it was erased, the ID no longer resolves; token-status answers ERASED for its token.'}
        </p>
        <p className="faint">
          Engine reply: <code>{reply.text}</code>
        </p>
      </div>
    </section>
  );
}

function TimelineSkeleton() {
  return (
    <div className="card" aria-busy="true" aria-label="Loading the subject">
      <div className="skeleton" style={{ height: 18, width: '30%' }} />
      <div className="skeleton-grid">
        {[0.9, 0.6, 0.75].map((w, i) => (
          <div
            key={i}
            className="skeleton"
            style={{ height: 46, width: `${w * 100}%`, animationDelay: `${i * 120}ms` }}
          />
        ))}
      </div>
    </div>
  );
}
