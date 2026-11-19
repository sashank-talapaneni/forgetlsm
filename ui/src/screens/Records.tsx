import { useEffect, useMemo, useState, type FormEvent } from 'react';
import {
  AlertTriangle,
  CalendarClock,
  FilePlus2,
  Lock,
  LockOpen,
  PencilLine,
  Search,
  SearchX,
  ShieldAlert,
  Unlock,
} from 'lucide-react';
import { BitemporalGrid } from '../components/BitemporalGrid';
import { Field, ReplyLine, useForm } from '../components/Form';
import { api, payloadField, payloadLabel, type EngineState, type RecordInfo, type Version } from '../lib/api';
import { checkExternalId, toDay } from '../lib/dates';
import { addDays, useSubject } from '../lib/useSubject';
import {
  validateCorrect,
  validateHold,
  validateInsert,
  validateRelease,
  validateRetention,
  type CorrectForm,
  type HoldForm,
  type InsertForm,
  type ReleaseForm,
  type RetentionForm,
} from '../lib/validation';

interface Props {
  engine: EngineState | null;
  revision: number;
  ready?: boolean;
}

type Action = 'insert' | 'correct' | 'retention' | 'hold';
const ACTIONS: { id: Action; label: string; icon: typeof FilePlus2 }[] = [
  { id: 'insert', label: 'Insert', icon: FilePlus2 },
  { id: 'correct', label: 'Correct', icon: PencilLine },
  { id: 'retention', label: 'Retention', icon: CalendarClock },
  { id: 'hold', label: 'Holds', icon: Lock },
];

interface Row {
  record: RecordInfo;
  versions: Version[];
  field: string | null;
  current: Version | undefined;
}

export function Records({ engine, revision, ready = true }: Props) {
  const today = engine?.today ?? '2027-01-01';
  const [extInput, setExtInput] = useState('S000001');
  const [extError, setExtError] = useState<string | null>(null);
  const [ext, setExt] = useState('S000001');
  const [action, setAction] = useState<Action>('insert');
  const [chosen, setChosen] = useState<string>('');
  const { load, reload } = useSubject(ext, revision, ready);

  const rows: Row[] = useMemo(() => {
    if (load.kind !== 'ok') return [];
    return load.data.records.map(({ record, history }) => {
      const versions = history.result?.versions ?? [];
      return {
        record,
        versions,
        field: versions.length ? payloadField(versions[0].payload) : null,
        current: versions.find((v) => v.tx_end === null && v.valid_end === null) ?? versions[versions.length - 1],
      };
    });
  }, [load]);
  const holds = load.kind === 'ok' ? load.data.subject.result?.holds ?? [] : [];
  const recordOptions = rows.map((r) => ({ id: r.record.record_id, label: `${r.field ?? 'record'} · ${r.record.record_id}` }));

  useEffect(() => {
    if (rows.length && !rows.some((r) => r.record.record_id === chosen)) setChosen(rows[0].record.record_id);
  }, [rows, chosen]);

  const show = (ev: FormEvent) => {
    ev.preventDefault();
    const err = checkExternalId(extInput);
    setExtError(err);
    if (!err) {
      setExt(extInput.trim());
      if (extInput.trim() === ext) void reload();
    }
  };
  const openAction = (a: Action, record?: string) => {
    setAction(a);
    if (record) setChosen(record);
  };

  return (
    <>
      <header className="screen-head">
        <div>
          <h1>Records</h1>
          <p className="muted">Insert and correct records, set retention, place and release holds. Every action runs one engine command.</p>
        </div>
        <form className="subject-form" onSubmit={show} noValidate aria-label="Choose a subject">
          <Field id="rec-ext" label="Subject ID" error={extError ?? undefined}>
            {(a) => (
              <input {...a} value={extInput} autoComplete="off" spellCheck={false} onChange={(e) => setExtInput(e.target.value)} />
            )}
          </Field>
          <button type="submit" className="btn">
            <Search aria-hidden="true" /> Show
          </button>
        </form>
      </header>

      <div className="records-layout">
        <section className="card subject-card" aria-labelledby="subject-title" aria-busy={load.kind === 'loading' || undefined}>
          <div className="section-head">
            <h2 id="subject-title">{ext}</h2>
            {load.kind === 'ok' && (
              <>
                <span className="chip">{rows.length} {rows.length === 1 ? 'record' : 'records'}</span>
                <span className="mono faint small truncate" title={load.data.subject.result?.token}>
                  token {load.data.subject.result?.token}
                </span>
              </>
            )}
          </div>
          {load.kind === 'loading' && <SubjectSkeleton />}
          {load.kind === 'error' && (
            <div className="banner red" role="alert">
              <AlertTriangle aria-hidden="true" />
              <span>
                <b>Cannot load {ext}.</b> {load.message}
              </span>
            </div>
          )}
          {load.kind === 'unreadable' &&
            (load.reply.status === 'ERASED' ? (
              <div className="banner red" role="status">
                <ShieldAlert aria-hidden="true" />
                <span>
                  <b>{ext} is being erased: access blocked.</b> Reads return ERASED and writes SUBJECT_ERASING. Engine
                  reply: <code>{load.reply.text}</code>
                </span>
              </div>
            ) : (
              <div className="empty compact-empty">
                <SearchX aria-hidden="true" />
                <h3>No subject {ext}</h3>
                <p>
                  Insert its first record with the form: the engine creates the subject. An erased subject's ID no longer
                  resolves, so inserting it again creates a new subject.
                </p>
              </div>
            ))}
          {load.kind === 'ok' && rows.length === 0 && (
            <div className="empty compact-empty">
              <SearchX aria-hidden="true" />
              <h3>{ext} has no records</h3>
            </div>
          )}
          {rows.length > 0 && (
            <div className="table-wrap">
              <table className="versions records-table">
                <caption className="sr-only">Records of {ext}</caption>
                <thead>
                  <tr>
                    <th scope="col">Record</th>
                    <th scope="col">Current value</th>
                    <th scope="col">Versions</th>
                    <th scope="col">Retention until</th>
                    <th scope="col">Policy</th>
                    <th scope="col">
                      <span className="sr-only">Actions</span>
                    </th>
                  </tr>
                </thead>
                <tbody>
                  {rows.map((r) => {
                    const retained = toDay(today)! < toDay(r.record.retention_until)!;
                    const held = holds.some((h) => h.active && (h.scope === 'SUBJECT' || h.record_id === r.record.record_id));
                    return (
                      <tr key={r.record.record_id} className={chosen === r.record.record_id ? 'chosen' : ''} onClick={() => setChosen(r.record.record_id)}>
                        <td>
                          <b>{r.field ?? 'record'}</b>
                          {held && <Lock aria-label="on hold" className="inline-icon amber-text" />}
                          <div className="mono faint small-id">{r.record.record_id}</div>
                        </td>
                        <td className="value">
                          <span className="truncate" title={r.current?.payload}>
                            {r.current ? payloadLabel(r.current.payload) : '—'}
                          </span>
                        </td>
                        <td>{r.versions.length}</td>
                        <td className="nowrap">
                          <span className={'chip' + (retained ? ' amber' : '')}>{r.record.retention_until}</span>
                        </td>
                        <td>{r.record.policy_class}</td>
                        <td className="row-actions">
                          <button
                            className="btn ghost sm icon-only"
                            onClick={() => openAction('correct', r.record.record_id)}
                            aria-label={`Correct record ${r.record.record_id}`}
                            title="Correct"
                          >
                            <PencilLine aria-hidden="true" />
                          </button>
                          <button
                            className="btn ghost sm icon-only"
                            onClick={() => openAction('retention', r.record.record_id)}
                            aria-label={`Set retention of record ${r.record.record_id}`}
                            title="Retention"
                          >
                            <CalendarClock aria-hidden="true" />
                          </button>
                        </td>
                      </tr>
                    );
                  })}
                </tbody>
              </table>
            </div>
          )}
          {rows.length > 0 &&
            (() => {
              const r = rows.find((x) => x.record.record_id === chosen) ?? rows[0];
              return (
                <div className="record-preview">
                  <h3>
                    {r.field ?? 'record'} <span className="mono faint small">{r.record.record_id}</span>
                    <a className="small push" href="#/timeline">
                      Open in the timeline
                    </a>
                  </h3>
                  <BitemporalGrid versions={r.versions} label={`Versions of record ${r.record.record_id}`} compact fresh={new Set()} />
                </div>
              );
            })()}
          {load.kind === 'ok' && (
            <div className="holds">
              <h3>Holds</h3>
              {holds.length === 0 ? (
                <p className="faint">No holds. A hold of either scope blocks erasure until it is released.</p>
              ) : (
                <ul className="hold-list">
                  {holds.map((h) => (
                    <li key={h.hold_id} className={h.active ? '' : 'released'}>
                      {h.active ? <Lock aria-hidden="true" className="amber-text" /> : <LockOpen aria-hidden="true" />}
                      <span className="mono">{h.hold_id}</span>
                      <span className={'chip' + (h.active ? ' amber' : '')}>{h.scope}</span>
                      <span className="faint truncate">{h.record_id ? `record ${h.record_id}` : 'every record'}</span>
                      <span className="faint">{h.active ? 'active' : 'released'}</span>
                    </li>
                  ))}
                </ul>
              )}
            </div>
          )}
        </section>

        <section className="card actions-card" aria-label="Actions">
          <div className="tabs" role="tablist" aria-label="Action">
            {ACTIONS.map(({ id, label, icon: Icon }) => (
              <button
                key={id}
                role="tab"
                className="tab"
                aria-selected={action === id}
                aria-controls="action-panel"
                id={`action-${id}`}
                onClick={() => setAction(id)}
              >
                <Icon aria-hidden="true" width={15} height={15} /> {label}
              </button>
            ))}
          </div>
          <div id="action-panel" role="tabpanel" aria-labelledby={`action-${action}`} className="screen-enter" key={action}>
            {action === 'insert' && (
              <InsertRecord
                ext={ext}
                today={today}
                onDone={(e) => {
                  if (e !== ext) {
                    setExtInput(e);
                    setExt(e);
                  } else void reload();
                }}
              />
            )}
            {action !== 'insert' && load.kind !== 'ok' && (
              <p className="faint form-note">Show an existing subject first: {ext} has no records to change.</p>
            )}
            {action === 'correct' && load.kind === 'ok' && rows.length > 0 && (
              <CorrectRecord ext={ext} today={today} records={recordOptions} chosen={chosen} onChoose={setChosen} onDone={reload} />
            )}
            {action === 'retention' && load.kind === 'ok' && rows.length > 0 && (
              <SetRetention ext={ext} records={recordOptions} chosen={chosen} onChoose={setChosen} onDone={reload} rows={rows} today={today} />
            )}
            {action === 'hold' && load.kind === 'ok' && (
              <HoldForms ext={ext} records={recordOptions} holds={holds.filter((h) => h.active).map((h) => h.hold_id)} onDone={reload} />
            )}
          </div>
        </section>
      </div>
    </>
  );
}

type Opt = { id: string; label: string };

function RecordSelect({ id, value, options, onChange, a }: { id: string; value: string; options: Opt[]; onChange: (v: string) => void; a: object }) {
  return (
    <select {...a} id={id} value={value} onChange={(e) => onChange(e.target.value)}>
      {options.map((o) => (
        <option key={o.id} value={o.id}>
          {o.label}
        </option>
      ))}
    </select>
  );
}

function InsertRecord({ ext, today, onDone }: { ext: string; today: string; onDone: (ext: string) => void }) {
  const f = useForm<keyof InsertForm>(
    { ext, valid_from: today, retention_until: addDays(today, 180), policy_class: '0', payload: '' },
    validateInsert,
    {
      run: (v) =>
        api.insert({
          ext: v.ext.trim(),
          valid_from: v.valid_from.trim(),
          retention_until: v.retention_until.trim(),
          policy_class: Number(v.policy_class),
          payload: v.payload.trim(),
        }),
      success: (r, v) => `Inserted record ${(r.result as { record_id: string }).record_id} for ${v.ext.trim()}`,
      onDone: (r) => r.ok && onDone(f.values.ext.trim()),
    },
  );
  useEffect(() => f.reset({ ext }), [ext]); // eslint-disable-line react-hooks/exhaustive-deps
  return (
    <form className="action-form" onSubmit={f.submit} noValidate aria-label="Insert a record">
      <p className="form-note">A new record starts one version valid from the given day with an open end.</p>
      <div className="form-row">
        <Field id="ins-ext" label="Subject ID" error={f.error('ext')} hint="new IDs create a subject">
          {(a) => <input {...a} value={f.values.ext} onChange={(e) => f.set('ext', e.target.value)} onBlur={() => f.blur('ext')} autoComplete="off" />}
        </Field>
        <Field id="ins-from" label="Valid from" error={f.error('valid_from')} hint="start included">
          {(a) => <input {...a} placeholder="YYYY-MM-DD" value={f.values.valid_from} onChange={(e) => f.set('valid_from', e.target.value)} onBlur={() => f.blur('valid_from')} />}
        </Field>
      </div>
      <div className="form-row">
        <Field id="ins-ret" label="Retention until" error={f.error('retention_until')} hint="erasure waits until this day">
          {(a) => <input {...a} placeholder="YYYY-MM-DD" value={f.values.retention_until} onChange={(e) => f.set('retention_until', e.target.value)} onBlur={() => f.blur('retention_until')} />}
        </Field>
        <Field id="ins-pc" label="Policy class" error={f.error('policy_class')}>
          {(a) => (
            <select {...a} value={f.values.policy_class} onChange={(e) => f.set('policy_class', e.target.value)}>
              <option value="0">0</option>
              <option value="1">1</option>
            </select>
          )}
        </Field>
      </div>
      <PayloadField id="ins-payload" value={f.values.payload} error={f.error('payload')} onChange={(v) => f.set('payload', v)} onBlur={() => f.blur('payload')} />
      <FormActions busy={f.busy} label="Insert record" icon={FilePlus2} />
      <ReplyLine reply={f.result} />
    </form>
  );
}

function PayloadField({ id, value, error, onChange, onBlur }: { id: string; value: string; error?: string; onChange: (v: string) => void; onBlur: () => void }) {
  return (
    <Field id={id} label="Payload (JSON object)" error={error} hint='for example {"field":"cgpa","value":9.2}' wide>
      {(a) => (
        <textarea
          {...a}
          rows={2}
          spellCheck={false}
          placeholder='{"field":"cgpa","value":9.2}'
          value={value}
          onChange={(e) => onChange(e.target.value)}
          onBlur={onBlur}
        />
      )}
    </Field>
  );
}

function FormActions({ busy, label, icon: Icon }: { busy: boolean; label: string; icon: typeof FilePlus2 }) {
  return (
    <div className="form-actions">
      <button type="submit" className="btn primary" disabled={busy} aria-busy={busy || undefined}>
        <Icon aria-hidden="true" className={busy ? 'spin' : undefined} />
        {busy ? 'Running…' : label}
      </button>
    </div>
  );
}

interface RecProps {
  ext: string;
  records: Opt[];
  chosen: string;
  onChoose: (id: string) => void;
  onDone: () => void;
}

function CorrectRecord({ ext, today, records, chosen, onChoose, onDone }: RecProps & { today: string }) {
  const f = useForm<keyof CorrectForm>({ record_id: chosen, valid_from: today, valid_to: '', payload: '' }, validateCorrect, {
    run: (v) =>
      api.correct(v.record_id, {
        ext,
        valid_from: v.valid_from.trim(),
        ...(v.valid_to.trim() ? { valid_to: v.valid_to.trim() } : {}),
        payload: v.payload.trim(),
      }),
    success: (r) => `Correction stored: ${(r.result as { version_ids: string[] }).version_ids.length} new version(s)`,
    onDone,
  });
  useEffect(() => f.reset({ record_id: chosen }), [chosen]); // eslint-disable-line react-hooks/exhaustive-deps
  return (
    <form className="action-form" onSubmit={f.submit} noValidate aria-label="Correct a record">
      <p className="form-note">
        The new value holds over [valid from, valid to). The engine re-states the old value outside it, so nothing is
        overwritten.
      </p>
      <Field id="cor-rec" label="Record" error={f.error('record_id')} wide>
        {(a) => <RecordSelect id="cor-rec" a={a} value={f.values.record_id} options={records} onChange={(v) => { f.set('record_id', v); onChoose(v); }} />}
      </Field>
      <div className="form-row">
        <Field id="cor-from" label="Valid from" error={f.error('valid_from')} hint="start included">
          {(a) => <input {...a} placeholder="YYYY-MM-DD" value={f.values.valid_from} onChange={(e) => f.set('valid_from', e.target.value)} onBlur={() => f.blur('valid_from')} />}
        </Field>
        <Field id="cor-to" label="Valid to (optional)" error={f.error('valid_to')} hint="end excluded; blank = open">
          {(a) => <input {...a} placeholder="open" value={f.values.valid_to} onChange={(e) => f.set('valid_to', e.target.value)} onBlur={() => f.blur('valid_to')} />}
        </Field>
      </div>
      <PayloadField id="cor-payload" value={f.values.payload} error={f.error('payload')} onChange={(v) => f.set('payload', v)} onBlur={() => f.blur('payload')} />
      <FormActions busy={f.busy} label="Store correction" icon={PencilLine} />
      <ReplyLine reply={f.result} />
    </form>
  );
}

function SetRetention({ ext, records, chosen, onChoose, onDone, rows, today }: RecProps & { rows: Row[]; today: string }) {
  const current = rows.find((r) => r.record.record_id === chosen)?.record.retention_until ?? '';
  const f = useForm<keyof RetentionForm>({ record_id: chosen, retention_until: current }, validateRetention, {
    run: (v) => api.retention(v.record_id, { ext, retention_until: v.retention_until.trim() }),
    success: (_r, v) => `Retention set to ${v.retention_until.trim()}`,
    onDone,
  });
  useEffect(() => f.reset({ record_id: chosen, retention_until: current }), [chosen, current]); // eslint-disable-line react-hooks/exhaustive-deps
  return (
    <form className="action-form" onSubmit={f.submit} noValidate aria-label="Set retention">
      <p className="form-note">
        Retention is active while today ({today}) is before this day. An erasure request waits for it; changing it
        rechecks postponed requests.
      </p>
      <Field id="ret-rec" label="Record" error={f.error('record_id')} wide>
        {(a) => <RecordSelect id="ret-rec" a={a} value={f.values.record_id} options={records} onChange={(v) => { f.set('record_id', v); onChoose(v); }} />}
      </Field>
      <Field id="ret-until" label="Retention until" error={f.error('retention_until')} hint={`now ${current}`}>
        {(a) => <input {...a} placeholder="YYYY-MM-DD" value={f.values.retention_until} onChange={(e) => f.set('retention_until', e.target.value)} onBlur={() => f.blur('retention_until')} />}
      </Field>
      <FormActions busy={f.busy} label="Set retention" icon={CalendarClock} />
      <ReplyLine reply={f.result} />
    </form>
  );
}

function HoldForms({ ext, records, holds, onDone }: { ext: string; records: Opt[]; holds: string[]; onDone: () => void }) {
  const place = useForm<keyof HoldForm>({ scope: 'SUBJECT', record_id: '' }, validateHold, {
    run: (v) => api.placeHold({ ext, scope: v.scope, ...(v.scope === 'RECORD' ? { record_id: v.record_id } : {}) }),
    success: (r, v) => `${v.scope} hold ${(r.result as { hold_id: string }).hold_id} placed`,
    onDone,
  });
  const release = useForm<keyof ReleaseForm>({ hold_id: holds[0] ?? '' }, validateRelease, {
    run: (v) => api.releaseHold(v.hold_id.trim()),
    success: (_r, v) => `Hold ${v.hold_id.trim()} released`,
    onDone,
  });
  useEffect(() => release.reset({ hold_id: holds[0] ?? '' }), [holds.join(',')]); // eslint-disable-line react-hooks/exhaustive-deps
  return (
    <div className="hold-forms">
      <form className="action-form" onSubmit={place.submit} noValidate aria-label="Place a hold">
        <h3>Place a hold</h3>
        <div className="form-row">
          <Field id="hold-scope" label="Scope" error={place.error('scope')}>
            {(a) => (
              <select
                {...a}
                value={place.values.scope}
                onChange={(e) => {
                  place.set('scope', e.target.value);
                  place.set('record_id', e.target.value === 'RECORD' ? records[0]?.id ?? '' : '');
                }}
              >
                <option value="SUBJECT">SUBJECT (every record)</option>
                <option value="RECORD">RECORD (one record)</option>
              </select>
            )}
          </Field>
          {place.values.scope === 'RECORD' && (
            <Field id="hold-rec" label="Record" error={place.error('record_id')}>
              {(a) => <RecordSelect id="hold-rec" a={a} value={place.values.record_id} options={records} onChange={(v) => place.set('record_id', v)} />}
            </Field>
          )}
        </div>
        <FormActions busy={place.busy} label="Place hold" icon={Lock} />
        <ReplyLine reply={place.result} />
      </form>
      <form className="action-form" onSubmit={release.submit} noValidate aria-label="Release a hold">
        <h3>Release a hold</h3>
        {holds.length === 0 ? (
          <p className="faint">No active holds on {ext}.</p>
        ) : (
          <>
            <Field id="hold-id" label="Active hold" error={release.error('hold_id')}>
              {(a) => (
                <select {...a} value={release.values.hold_id} onChange={(e) => release.set('hold_id', e.target.value)}>
                  {holds.map((h) => (
                    <option key={h} value={h}>
                      {h}
                    </option>
                  ))}
                </select>
              )}
            </Field>
            <FormActions busy={release.busy} label="Release hold" icon={Unlock} />
            <ReplyLine reply={release.result} />
          </>
        )}
      </form>
    </div>
  );
}

function SubjectSkeleton() {
  return (
    <div className="skeleton-grid" aria-label="Loading the subject">
      {[0.95, 0.8, 0.6].map((w, i) => (
        <div key={i} className="skeleton" style={{ height: 38, width: `${w * 100}%`, animationDelay: `${i * 120}ms` }} />
      ))}
    </div>
  );
}
