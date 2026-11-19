import { useEffect, useRef } from 'react';
import { Link2, Link2Off } from 'lucide-react';
import type { AuditEvent } from '../lib/api';

export interface ChainVerdict {
  ok: boolean;
  outcome: string;
  seq: number | null; // first bad event
}

interface Props {
  events: AuditEvent[];
  verdict?: ChainVerdict | null;
  /** increments to replay the verify sweep */
  sweep?: number;
  selected?: number | null;
  onSelect?: (seq: number) => void;
  label: string;
  compact?: boolean;
}

export const short = (h?: string) => (h ? h.slice(0, 8) : '—');

/** Status of one event's block under a verify verdict. */
export function blockStatus(seq: number, verdict?: ChainVerdict | null): 'verified' | 'broken' | 'unverified' | 'idle' {
  if (!verdict) return 'idle';
  if (verdict.ok) return 'verified';
  if (verdict.seq === null) return 'unverified';
  if (seq < verdict.seq) return 'verified';
  return seq === verdict.seq ? 'broken' : 'unverified';
}

/**
 * The audit log as a hash chain (ADR-27 item 5): one block per event (type, short hash),
 * each linked to the previous block's hash. Verify sweeps along the chain; a failure
 * breaks the link into the first bad event and greys out everything after it.
 */
export function ChainStrip({ events, verdict, sweep = 0, selected, onSelect, label, compact }: Props) {
  const strip = useRef<HTMLOListElement>(null);
  const count = events.length;
  useEffect(() => {
    const el = strip.current;
    if (el) el.scrollLeft = el.scrollWidth;
  }, [count]);
  useEffect(() => {
    const el = strip.current;
    if (!el || !verdict || verdict.ok || verdict.seq === null) return;
    const bad = el.querySelector<HTMLElement>(`[data-seq="${verdict.seq}"]`);
    bad?.scrollIntoView?.({ block: 'nearest', inline: 'center', behavior: 'smooth' });
  }, [verdict]);
  const step = Math.max(25, Math.min(90, 1200 / Math.max(1, count)));

  return (
    <ol className={'chain' + (compact ? ' compact' : '')} ref={strip} aria-label={label} key={sweep}>
      <li className="genesis" aria-label="Genesis: 32 zero bytes">
        <span className="mono">0000…</span>
        <span>genesis</span>
      </li>
      {events.map((e, i) => {
        const st = blockStatus(e.seq, verdict);
        const prev = i === 0 ? '0'.repeat(64) : events[i - 1].hash;
        const linked = e.prev_hash !== undefined && e.prev_hash === prev;
        return (
          <li
            key={e.seq}
            data-seq={e.seq}
            className={'link-block ' + st + (e.malformed ? ' malformed' : '') + (selected === e.seq ? ' selected' : '')}
            style={{ ['--i' as string]: i, ['--step' as string]: `${step}ms` }}
          >
            <span className={'link' + (st === 'broken' || (!linked && !e.malformed) ? ' cut' : '')} aria-hidden="true">
              {st === 'broken' ? <Link2Off /> : <Link2 />}
            </span>
            <button
              className="block"
              onClick={() => onSelect?.(e.seq)}
              aria-pressed={onSelect ? selected === e.seq : undefined}
              aria-label={`Event ${e.seq}${e.event_type ? ` ${e.event_type}` : ''}${st === 'broken' ? ', broken link' : st === 'verified' ? ', verified' : ''}`}
              tabIndex={onSelect ? 0 : -1}
            >
              <span className="block-seq mono">#{e.seq}</span>
              <span className="block-type truncate">{e.malformed ? 'MALFORMED LINE' : e.event_type}</span>
              {!compact && (
                <>
                  <span className="block-hash mono">hash {short(e.hash)}</span>
                  <span className="block-prev mono">prev {short(e.prev_hash)}</span>
                </>
              )}
              {st === 'broken' && <span className="block-flag">{verdict?.outcome}</span>}
            </button>
          </li>
        );
      })}
    </ol>
  );
}
