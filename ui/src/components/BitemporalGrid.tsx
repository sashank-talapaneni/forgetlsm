import { useMemo } from 'react';
import { layoutVersions, type VersionRect } from '../lib/geometry';
import { fromDay, toDay, txToDayString } from '../lib/dates';
import { payloadLabel, type Version } from '../lib/api';

interface Props {
  versions: Version[];
  /** version_ids the engine returned for the as-of read. */
  highlight?: ReadonlySet<string>;
  asOf?: { v: string; kUs: number } | null;
  label: string;
  /** Smaller grid for the all-records view. */
  compact?: boolean;
  /** version_ids that arrived since the last load: they flash once. */
  fresh?: ReadonlySet<string>;
}

// Full: wide and short, so it fills a laptop-width card without letterboxing.
// Compact: a narrower view box, so its text stays readable in a half-width card.
const SIZES = {
  full: { w: 1120, h: 340, box: { left: 150, right: 1088, top: 24, bottom: 278 } },
  compact: { w: 620, h: 300, box: { left: 118, right: 596, top: 20, bottom: 236 } },
};

/** Fit a label into a width: about 9.5 viewBox units per character at the label size. */
export function fitLabel(text: string, width: number, perChar = 9.5): string | null {
  const max = Math.floor(width / perChar);
  if (max < 4) return null;
  return text.length <= max ? text : text.slice(0, max - 1) + '…';
}

/** Label for a commit time: the day, plus the µs offset when several commits share a day. */
function txLabels(ticks: number[]): string[] {
  return ticks.map((t) => {
    const day = txToDayString(t);
    const first = ticks.find((u) => txToDayString(u) === day) as number;
    return t === first ? day : `${day.slice(5)} +${t - first} µs`;
  });
}

/** Which tick labels to draw so neighbours keep a minimum gap (positions ascending). */
export function spaced(pos: number[], gap: number, limit: number): boolean[] {
  let last = -Infinity;
  return pos.map((p) => {
    if (p - last < gap || p > limit) return false;
    last = p;
    return true;
  });
}

function edgeClass(r: VersionRect, hi: boolean): string {
  return ['ver', r.superseded ? 'superseded' : 'current', hi ? 'hit' : ''].filter(Boolean).join(' ');
}

export function BitemporalGrid({ versions, highlight, asOf, label, compact, fresh }: Props) {
  const { w: W, h: H, box: BOX } = compact ? SIZES.compact : SIZES.full;
  const vDay = asOf ? toDay(asOf.v) : null;
  const L = useMemo(
    () => layoutVersions(versions, { box: BOX, extraValidDays: vDay === null ? [] : [vDay] }),
    [versions, vDay, BOX],
  );
  const tx = txLabels(L.txTicks);
  const hit = (r: VersionRect) => highlight?.has(r.version.version_id) ?? false;

  return (
    <svg
      className={'grid' + (compact ? ' compact' : '')}
      viewBox={`0 0 ${W} ${H}`}
      role="img"
      aria-label={`${label}: valid time across, transaction time up, one rectangle per version`}
    >
      <defs>
        <pattern id="hatch" width="10" height="10" patternUnits="userSpaceOnUse" patternTransform="rotate(45)">
          <rect width="10" height="10" className="hatch-bg" />
          <line x1="0" y1="0" x2="0" y2="10" className="hatch-line" />
        </pattern>
        <pattern id="hatch-hit" width="10" height="10" patternUnits="userSpaceOnUse" patternTransform="rotate(45)">
          <rect width="10" height="10" className="hatch-hit-bg" />
          <line x1="0" y1="0" x2="0" y2="10" className="hatch-hit-line" />
        </pattern>
        <marker id="arrow" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="7" markerHeight="7" orient="auto">
          <path d="M0,0 L10,5 L0,10 z" className="arrow-head" />
        </marker>
      </defs>

      {/* grid lines at every interval boundary */}
      {L.validTicks.map((d) => (
        <line key={'gx' + d} className="gl" x1={L.x(d)} x2={L.x(d)} y1={BOX.top} y2={BOX.bottom} />
      ))}
      {L.txTicks.map((t) => (
        <line key={'gy' + t} className="gl" x1={BOX.left} x2={BOX.right} y1={L.y(t)} y2={L.y(t)} />
      ))}
      <line className="axis" x1={BOX.left} x2={BOX.right} y1={BOX.bottom} y2={BOX.bottom} />
      <line className="axis" x1={BOX.left} x2={BOX.left} y1={BOX.top} y2={BOX.bottom} />

      {L.rects.map((r) => {
        const on = hit(r);
        const w = r.x2 - r.x1;
        const h = r.yStart - r.yEnd;
        return (
          <g
            key={r.version.version_id}
            className={edgeClass(r, on) + (fresh?.has(r.version.version_id) ? ' fresh' : '')}
            data-testid={`ver-${r.version.version_id}`}
          >
            <title>
              {`Version ${r.ordinal} (${r.version.version_id}): valid [${r.version.valid_start}, ${
                r.version.valid_end ?? 'open'
              }), ${r.superseded ? 'superseded' : 'current'}`}
            </title>
            <rect className="body" x={r.x1} y={r.yEnd} width={w} height={h} />
            {/* included start edges: solid */}
            <line className="edge-in" x1={r.x1} x2={r.x1} y1={r.yEnd} y2={r.yStart} />
            <line className="edge-in" x1={r.x1} x2={r.x2} y1={r.yStart} y2={r.yStart} />
            {/* excluded end edges: dashed; open ends: an arrow to the plot edge */}
            {r.openValid ? (
              <line className="open" x1={r.x2 - 30} x2={r.x2 + 4} y1={(r.yStart + r.yEnd) / 2} y2={(r.yStart + r.yEnd) / 2} markerEnd="url(#arrow)" />
            ) : (
              <line className="edge-out" x1={r.x2} x2={r.x2} y1={r.yEnd} y2={r.yStart} />
            )}
            {r.openTx ? (
              <line className="open" x1={r.x1 + 14} x2={r.x1 + 14} y1={r.yEnd + 30} y2={r.yEnd - 4} markerEnd="url(#arrow)" />
            ) : (
              <line className="edge-out" x1={r.x1} x2={r.x2} y1={r.yEnd} y2={r.yEnd} />
            )}
            {h > 26 &&
              (() => {
                const full = `#${r.ordinal} · ${payloadLabel(r.version.payload)}`;
                const fit = fitLabel(full, w - (r.openValid ? 66 : 34));
                return fit ? (
                  <text className="vlabel" x={r.x1 + 24} y={r.yStart - 11}>
                    {fit}
                  </text>
                ) : null;
              })()}
          </g>
        );
      })}

      {asOf && vDay !== null && (
        <g className="crosshair" aria-hidden="true">
          <line x1={L.x(vDay)} x2={L.x(vDay)} y1={BOX.top - 6} y2={BOX.bottom} />
          <line x1={BOX.left} x2={BOX.right} y1={L.y(asOf.kUs)} y2={L.y(asOf.kUs)} />
          <circle cx={L.x(vDay)} cy={L.y(asOf.kUs)} r="8" />
        </g>
      )}

      <g className="ticks" textAnchor="middle">
        {spaced(L.validTicks.map(L.x), 96, BOX.right - 60).map((keep, i) =>
          keep ? (
            <text key={'tx' + L.validTicks[i]} x={L.x(L.validTicks[i])} y={BOX.bottom + 26}>
              {fromDay(L.validTicks[i])}
            </text>
          ) : null,
        )}
        <text x={BOX.right} y={BOX.bottom + 26} textAnchor="end">
          open →
        </text>
      </g>
      <g className="ticks" textAnchor="end">
        {spaced(L.txTicks.map((t) => -L.y(t)), 22, -BOX.top - 18).map((keep, i) =>
          keep ? (
            <text key={'ty' + L.txTicks[i]} x={BOX.left - 10} y={L.y(L.txTicks[i]) + 5}>
              {tx[i]}
            </text>
          ) : null,
        )}
        <text x={BOX.left - 10} y={BOX.top + 6}>
          open ↑
        </text>
      </g>
      <text className="axis-title" x={(BOX.left + BOX.right) / 2} y={H - 12} textAnchor="middle">
        {compact ? 'valid time' : 'valid time: when it was true'}
      </text>
      <text
        className="axis-title"
        x={20}
        y={(BOX.top + BOX.bottom) / 2}
        textAnchor="middle"
        transform={`rotate(-90 20 ${(BOX.top + BOX.bottom) / 2})`}
      >
        {compact ? 'recorded' : 'transaction time: when it was recorded'}
      </text>
    </svg>
  );
}
