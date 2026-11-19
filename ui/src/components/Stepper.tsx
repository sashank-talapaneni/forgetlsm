import { useEffect, useRef } from 'react';
import { Ban, Check, Hourglass, Loader2, PauseCircle } from 'lucide-react';
import { formatTx } from '../lib/dates';
import type { StepperModel } from '../lib/erasure';

/**
 * The seven erasure steps as an animated vertical stepper (ADR-27 item 4). Steps that
 * finished since the last render fill one after another (staggered), so a jump from
 * REQUESTED to COMPLETED still reads as a sequence.
 */
export function Stepper({ model, compact }: { model: StepperModel; compact?: boolean }) {
  const prevDone = useRef<number | null>(null);
  const done = model.steps.filter((s) => s.status === 'done').length;
  const from = prevDone.current ?? done; // first render: no stagger
  useEffect(() => {
    prevDone.current = done;
  }, [done]);

  return (
    <ol className={'stepper' + (compact ? ' compact' : '')} aria-label="Erasure steps">
      {model.steps.map((s, i) => {
        const fresh = s.status === 'done' && i >= from;
        const Icon =
          s.status === 'done'
            ? Check
            : s.status === 'current'
              ? Loader2
              : s.status === 'waiting'
                ? s.state === 'POSTPONED'
                  ? Hourglass
                  : PauseCircle
                : s.status === 'cancelled'
                  ? Ban
                  : null;
        return (
          <li
            key={s.n}
            className={'step ' + s.status + (fresh ? ' fresh' : '')}
            style={fresh ? { ['--delay' as string]: `${(i - from) * 140}ms` } : undefined}
            aria-current={s.status === 'current' || s.status === 'waiting' ? 'step' : undefined}
          >
            <span className="step-dot" aria-hidden="true">
              {Icon ? <Icon className={s.status === 'current' ? 'spin-slow' : undefined} /> : s.n}
            </span>
            <div className="step-body">
              <span className="step-title">
                <span className="sr-only">Step {s.n}, {s.status}: </span>
                {s.title}
              </span>
              {!compact && (
                <span className="step-meta">
                  <span className="mono">{s.state}</span>
                  {s.at !== null && <span className="mono">{formatTx(s.at)}</span>}
                  {s.note && <span>{s.note}</span>}
                </span>
              )}
            </div>
          </li>
        );
      })}
      {model.phase === 'cancelled' && (
        <li className="step cancelled-row">
          <span className="step-dot" aria-hidden="true">
            <Ban />
          </span>
          <div className="step-body">
            <span className="step-title">Cancelled</span>
            {!compact && (
              <span className="step-meta">
                <span className="mono">CANCELLED</span>
                {model.cancelledAt !== null && <span className="mono">{formatTx(model.cancelledAt)}</span>}
              </span>
            )}
          </div>
        </li>
      )}
    </ol>
  );
}
