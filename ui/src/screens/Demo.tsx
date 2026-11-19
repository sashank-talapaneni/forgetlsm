import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  ArrowLeft,
  ArrowRight,
  Check,
  Maximize2,
  Minimize2,
  Play,
  RotateCcw,
} from 'lucide-react';
import { BitemporalGrid } from '../components/BitemporalGrid';
import { ChainStrip, type ChainVerdict } from '../components/ChainStrip';
import { Stepper } from '../components/Stepper';
import { useToast } from '../components/Toasts';
import { api, type AuditEvent, type DemoStep, type EngineState, type Reply, type Version, type VerifyResult } from '../lib/api';
import { MICROS_PER_DAY, toDay } from '../lib/dates';
import { erasureSteps } from '../lib/erasure';
import { useSubject } from '../lib/useSubject';

interface Props {
  engine: EngineState | null;
  revision: number;
  ready?: boolean;
  presenting: boolean;
  onPresent: (on: boolean) => void;
}

/** What the presenter says at each step (docs/evaluation.md section 2). */
export const NARRATION: Record<number, { title: string; say: string; view: 'grid' | 'erasure' | 'chain' }> = {
  1: { title: 'Two records for one student', view: 'grid', say: 'It is 1 January 2027. One student, two records: a CGPA of 9.2 and an advisory note, each with its own retention date.' },
  2: { title: 'A correction keeps history', view: 'grid', say: 'On 10 March the CGPA is corrected to 9.5 from 1 March. Nothing is overwritten: the engine now holds three versions.' },
  3: { title: 'What did we know, and when?', view: 'grid', say: 'Same valid day, two transaction days: on 6 March we believed 9.2 for 5 March; from 11 March we know it was 9.5.' },
  4: { title: 'Erasure requested, postponed', view: 'erasure', say: 'On 15 March the student asks to be erased. Both records are still under retention, so the engine postpones and names every blocker with its date.' },
  5: { title: 'A legal hold', view: 'erasure', say: 'In June a hold is placed. On 1 July retention is over, yet the request stays postponed: now the hold blocks it.' },
  6: { title: 'Release: authorized and blocked', view: 'erasure', say: 'Releasing the hold authorizes the erasure and blocks access in the same instant. This demo pauses right after the block.' },
  7: { title: 'Every read says ERASED', view: 'erasure', say: 'Every read now returns ERASED and a correction is refused with SUBJECT_ERASING, before and after an engine restart.' },
  8: { title: 'The key is destroyed', view: 'erasure', say: 'Resume: the subject key file is overwritten and deleted. The key directory before and after shows it is gone.' },
  9: { title: 'Files cleaned and checked', view: 'erasure', say: 'The cleanup job compacts the subject out of the data files. Its file check finds 0 hits and the request completes.' },
  10: { title: 'A tamper-evident log', view: 'chain', say: 'The audit log is hash-chained. It verifies; after one byte is flipped, verify names the exact event that was edited.' },
};

const STORE = 'forgetlsm.demo.steps';
function loadSteps(): DemoStep[] {
  try {
    return JSON.parse(sessionStorage.getItem(STORE) ?? '[]') as DemoStep[];
  } catch {
    return [];
  }
}
function saveSteps(s: DemoStep[]) {
  try {
    sessionStorage.setItem(STORE, JSON.stringify(s));
  } catch {
    /* the outputs just are not kept across reloads */
  }
}

export function Demo({ engine, revision, ready = true, presenting, onPresent }: Props) {
  const toast = useToast();
  // A step this tab just ran counts as done until the engine state catches up (the WS update
  // can arrive after the HTTP reply); after 5 s the engine's own count wins again.
  const [justRan, setJustRan] = useState<{ step: number; at: number } | null>(null);
  const engineDone = engine?.demo.done ?? 0;
  const done = justRan && Date.now() - justRan.at < 5000 ? Math.max(engineDone, justRan.step) : engineDone;
  const [steps, setSteps] = useState<DemoStep[]>(loadSteps);
  const [selected, setSelected] = useState<number>(() => (engine ? Math.min(10, engine.demo.done + 1) : 1));
  const placed = useRef(engine !== null);
  // Once the engine state arrives, start on the next step to run.
  useEffect(() => {
    if (engine && !placed.current) {
      placed.current = true;
      setSelected(Math.min(10, engine.demo.done + 1));
    }
  }, [engine]);
  const [running, setRunning] = useState<number | null>(null);
  const resetArmed = useRef<number>(0);

  // Outputs kept for this tab must match the engine's progress (the bridge may have restarted).
  useEffect(() => {
    if (!engine) return;
    if (justRan && engine.demo.done >= justRan.step) setJustRan(null);
    if (justRan && engine.demo.done < justRan.step && Date.now() - justRan.at < 5000) return;
    setSteps((s) => {
      const keep = s.filter((x) => x.step <= engine.demo.done);
      if (keep.length !== s.length) saveSteps(keep);
      return keep;
    });
  }, [engine, justRan]);

  const run = useCallback(
    async (n: number) => {
      if (running !== null) return;
      setRunning(n);
      setSelected(n);
      try {
        const r = await api.demo(n);
        if ('step' in r) {
          setJustRan({ step: n, at: Date.now() });
          setSteps((s) => {
            const next = [...s.filter((x) => x.step !== n), r].sort((a, b) => a.step - b.step);
            saveSteps(next);
            return next;
          });
        }
      } catch (e) {
        toast.show('error', `Step ${n} failed`, (e as Error).message);
      } finally {
        setRunning(null);
      }
    },
    [running, toast],
  );

  const reset = useCallback(async () => {
    setRunning(0);
    try {
      await api.demo(0);
      saveSteps([]);
      setSteps([]);
      setJustRan(null);
      setSelected(1);
      toast.show('success', 'Demo restarted on empty directories');
    } catch (e) {
      toast.show('error', 'Restart failed', (e as Error).message);
    } finally {
      setRunning(null);
    }
  }, [toast]);

  const next = useCallback(() => {
    if (selected <= done && selected < 10) {
      const n = selected + 1;
      if (n === done + 1) void run(n);
      else setSelected(n);
    } else if (selected === done + 1) void run(selected);
  }, [selected, done, run]);
  const back = useCallback(() => setSelected((s) => Math.max(1, s - 1)), []);
  const armReset = useCallback(() => {
    const now = Date.now();
    if (now - resetArmed.current < 2500) {
      resetArmed.current = 0;
      void reset();
    } else {
      resetArmed.current = now;
      toast.show('info', 'Press R again to restart the demo', 'It deletes the demo data and starts on empty directories.');
    }
  }, [reset, toast]);

  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      const t = e.target as HTMLElement | null;
      if (t && ['INPUT', 'TEXTAREA', 'SELECT'].includes(t.tagName)) return;
      if (e.altKey || e.ctrlKey || e.metaKey) return;
      if (e.key === 'ArrowRight') {
        e.preventDefault();
        next();
      } else if (e.key === 'ArrowLeft') {
        e.preventDefault();
        back();
      } else if (e.key === 'r' || e.key === 'R') {
        e.preventDefault();
        armReset();
      } else if (e.key === 'Escape' && presenting) {
        onPresent(false);
      }
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [next, back, armReset, presenting, onPresent]);

  const result = steps.find((s) => s.step === selected) ?? null;
  const info = NARRATION[selected];
  const isNext = selected === done + 1;

  return (
    <div className={'demo' + (presenting ? ' presenting' : '')}>
      <header className="demo-head">
        <div>
          <h1>Demo</h1>
          <p className="muted">The ten steps of the evaluation demo, each one real engine run. Config D, simulated clock, subject S000001.</p>
        </div>
        <div className="demo-controls">
          <div className="segments demo-segments" aria-label={`Progress: ${done} of 10 steps run`}>
            {Array.from({ length: 10 }, (_, i) => (
              <span key={i} className={(i < done ? 'done' : '') + (i + 1 === selected ? ' at' : '')} />
            ))}
          </div>
          <span className="faint small nowrap">{done}/10 run</span>
          <button className="btn sm" onClick={back} disabled={selected <= 1} aria-keyshortcuts="ArrowLeft">
            <ArrowLeft aria-hidden="true" /> Back
          </button>
          <button className="btn primary sm" onClick={next} disabled={running !== null || (selected === 10 && done === 10) || (selected > done + 1)} aria-keyshortcuts="ArrowRight">
            {isNext ? <Play aria-hidden="true" /> : <ArrowRight aria-hidden="true" />} {isNext ? `Run step ${selected}` : 'Next'}
          </button>
          <button className="btn ghost sm" onClick={armReset} disabled={running !== null} aria-keyshortcuts="R">
            <RotateCcw aria-hidden="true" /> Reset
          </button>
          <button className="btn ghost sm icon" onClick={() => onPresent(!presenting)} aria-label={presenting ? 'Exit presenter mode (Escape)' : 'Presenter mode: full screen'} title={presenting ? 'Exit presenter mode (Escape)' : 'Presenter mode'}>
            {presenting ? <Minimize2 aria-hidden="true" /> : <Maximize2 aria-hidden="true" />}
          </button>
        </div>
      </header>
      <p className="keys faint small" aria-hidden="true">
        <kbd>→</kbd> next / run <kbd>←</kbd> back <kbd>R</kbd> <kbd>R</kbd> reset {presenting && <><kbd>Esc</kbd> exit</>}
      </p>

      <div className="demo-layout">
        <ol className="demo-steps" aria-label="Demo steps">
          {Array.from({ length: 10 }, (_, i) => i + 1).map((n) => {
            const status = n <= done ? 'done' : n === done + 1 ? 'next' : 'later';
            return (
              <li key={n} className={'demo-step ' + status + (n === selected ? ' selected' : '')}>
                <button className="demo-step-pick" onClick={() => setSelected(n)} aria-current={n === selected ? 'step' : undefined}>
                  <span className="demo-num" aria-hidden="true">
                    {status === 'done' ? <Check /> : n}
                  </span>
                  <span className="demo-step-text">
                    <span className="sr-only">Step {n}, {status === 'done' ? 'done' : status === 'next' ? 'next to run' : 'not run yet'}: </span>
                    <b>{NARRATION[n].title}</b>
                  </span>
                </button>
                {status === 'next' && (
                  <button className="btn primary sm run" onClick={() => void run(n)} disabled={running !== null} aria-label={`Run step ${n}`}>
                    <Play aria-hidden="true" className={running === n ? 'spin' : undefined} /> {running === n ? 'Running' : 'Run'}
                  </button>
                )}
              </li>
            );
          })}
        </ol>

        <section className="card demo-panel screen-enter" key={selected} aria-labelledby="demo-step-title" aria-live="polite">
          <div className="demo-panel-head">
            <span className="chip">Step {selected}</span>
            <h2 id="demo-step-title">{info.title}</h2>
          </div>
          <p className="say">
            <span className="say-label">Say</span>
            {info.say}
          </p>
          <div className="demo-body">
            <div className="demo-output" aria-label={`Engine output of step ${selected}`}>
              {running === selected ? (
                <div className="skeleton-grid">
                  {[0.7, 0.9, 0.5, 0.8].map((w, i) => (
                    <div key={i} className="skeleton" style={{ height: 14, width: `${w * 100}%`, animationDelay: `${i * 90}ms` }} />
                  ))}
                </div>
              ) : result ? (
                <pre>
                  {result.lines.map((l, i) => (
                    <span key={i} className={l.startsWith('$ ') ? 'cmd-line' : l.startsWith('(exit') ? 'exit-line' : undefined}>
                      {l + '\n'}
                    </span>
                  ))}
                </pre>
              ) : selected <= done ? (
                <p className="faint">This step ran before this page was opened, so its output is not kept here. The engine state on the right is live; Reset runs the demo again.</p>
              ) : (
                <p className="faint">{isNext ? 'Press Run (or →) to run this step on the engine.' : `Run steps ${done + 1} to ${selected - 1} first.`}</p>
              )}
            </div>
            <DemoView step={selected} result={result} engine={engine} revision={revision} ready={ready} />
          </div>
        </section>
      </div>
    </div>
  );
}

/** The matching view next to the output: the engine as it is now. */
function DemoView({ step, result, engine, revision, ready }: { step: number; result: DemoStep | null; engine: EngineState | null; revision: number; ready: boolean }) {
  const view = NARRATION[step].view;
  return (
    <aside className="demo-view" aria-label="Matching view">
      <span className="demo-view-label faint small">Live view</span>
      {view === 'grid' && <GridView step={step} result={result} revision={revision} ready={ready} />}
      {view === 'erasure' && <ErasureView engine={engine} demoRequest={demoRequestId(result, engine)} />}
      {view === 'chain' && <ChainView result={result} revision={revision} ready={ready} />}
    </aside>
  );
}

function GridView({ step, result, revision, ready }: { step: number; result: DemoStep | null; revision: number; ready: boolean }) {
  const { load } = useSubject('S000001', revision, ready);
  if (load.kind === 'loading') return <div className="skeleton" style={{ height: 180 }} />;
  if (load.kind !== 'ok' || !load.data.records.length)
    return <p className="faint">S000001 has no readable records now{load.kind === 'unreadable' ? ` (${load.reply.status})` : ''}.</p>;
  const cgpa = load.data.records[0];
  const versions: Version[] = cgpa.history.result?.versions ?? [];
  // Step 3: highlight what the engine returned for the second query (k 2027-03-11).
  const reads = (result?.commands ?? []).filter((c) => c.command.includes('--mode bitemporal')) as Reply<{ versions: Version[] }>[];
  const lastRead = step === 3 ? reads[reads.length - 1] : undefined;
  const k = lastRead?.command.match(/--k (\S+)/)?.[1];
  return (
    <BitemporalGrid
      versions={versions}
      compact
      label="CGPA record of S000001"
      highlight={new Set((lastRead?.result?.versions ?? []).map((v) => v.version_id))}
      asOf={lastRead && k && toDay(k) !== null ? { v: '2027-03-05', kUs: toDay(k)! * MICROS_PER_DAY } : null}
    />
  );
}

/** The demo's own erasure request: the one demo step 4 created (else the oldest request). */
function demoRequestId(result: DemoStep | null, engine: EngineState | null): string | null {
  const stored = loadSteps().find((s) => s.step === 4) ?? result;
  const req = stored?.commands.find((c) => c.command.startsWith('forgetlsm erase request'));
  const id = (req?.result as { request_id?: string } | null)?.request_id;
  if (id) return id;
  const all = [...(engine?.requests ?? [])].sort((a, b) => a.request_id.length - b.request_id.length || a.request_id.localeCompare(b.request_id));
  return all[0]?.request_id ?? null;
}

function ErasureView({ engine, demoRequest }: { engine: EngineState | null; demoRequest: string | null }) {
  const req = engine?.requests.find((r) => r.request_id === demoRequest);
  if (!req) return <p className="faint">No erasure request yet.</p>;
  return (
    <div className="demo-erasure">
      <Stepper model={erasureSteps(req)} compact />
      {req.state === 'POSTPONED' && (
        <ul className="blockers small">
          {req.blockers.map((b, i) => (
            <li key={i}>
              <span className="mono">{b.reason}</span> {b.retention_until ? `until ${b.retention_until}` : b.hold_id ? `hold ${b.hold_id}` : ''}
            </li>
          ))}
          {req.recheck_day && <li>recheck {req.recheck_day}</li>}
        </ul>
      )}
    </div>
  );
}

function ChainView({ result, revision, ready }: { result: DemoStep | null; revision: number; ready: boolean }) {
  const [events, setEvents] = useState<AuditEvent[]>([]);
  useEffect(() => {
    if (ready) void api.audit().then((a) => setEvents(a.events)).catch(() => undefined);
  }, [revision, ready]);
  const verifies = (result?.commands ?? []).filter((c) => c.command.endsWith('verify-log')) as Reply<VerifyResult>[];
  const last = verifies[verifies.length - 1];
  const verdict: ChainVerdict | null = useMemo(
    () => (last?.result ? { ok: last.result.ok, outcome: last.result.outcome, seq: last.result.seq } : null),
    [last],
  );
  if (!events.length) return <p className="faint">No audit events yet.</p>;
  return <ChainStrip events={events} verdict={verdict} label="Audit chain" compact />;
}
