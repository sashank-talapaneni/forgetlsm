// Layout of a record's versions on the bitemporal grid (P8b, ADR-25).
//
// x = valid time (days), y = transaction time, both half-open [start, end). A closed end is
// drawn at the exact coordinate of the end value, so two adjacent intervals share one edge
// and never overlap. Open ends run to the plot edge and are flagged.
//
// The transaction axis is piecewise linear between the distinct commit times of the record
// (every start and end), one equal band per gap, plus one band above the last commit for
// "open". Several commits on one simulated day stay apart, and order is preserved. The UI
// never decides which version a read returns; the engine does (GET /api/query).

import { scaleLinear } from 'd3-scale';
import { max, min } from 'd3-array';
import { toDay } from './dates';
import type { Version } from './api';

export interface Box {
  left: number;
  right: number;
  top: number;
  bottom: number;
}

export interface VersionRect {
  version: Version;
  ordinal: number; // 1-based, by transaction start then valid start
  x1: number; // valid start (included)
  x2: number; // valid end (excluded) or the right edge
  yStart: number; // transaction start (included), the lower edge in SVG terms
  yEnd: number; // transaction end (excluded) or the top edge
  openValid: boolean;
  openTx: boolean;
  superseded: boolean; // tx_end set: a later commit replaced it
}

export interface Layout {
  rects: VersionRect[];
  box: Box;
  validDomain: [number, number]; // days
  x: (day: number) => number;
  y: (txUs: number) => number;
  validTicks: number[]; // days
  txTicks: number[]; // µs: the commit times
}

export interface LayoutOptions {
  box?: Box;
  extraValidDays?: number[]; // e.g. the as-of valid day, kept inside the domain
}

export const DEFAULT_BOX: Box = { left: 150, right: 860, top: 30, bottom: 330 };

function dayOf(s: string): number {
  const d = toDay(s);
  if (d === null) throw new Error(`bad date from the engine: ${s}`);
  return d;
}

const snap = (v: number) => Math.round(v * 8) / 8;

export function layoutVersions(versions: Version[], opts: LayoutOptions = {}): Layout {
  const box = opts.box ?? DEFAULT_BOX;
  const sorted = [...versions].sort(
    (a, b) => a.tx_start - b.tx_start || dayOf(a.valid_start) - dayOf(b.valid_start),
  );

  // Valid axis: from the earliest start to the latest finite value, padded.
  const starts = sorted.map((v) => dayOf(v.valid_start));
  const ends = sorted.filter((v) => v.valid_end !== null).map((v) => dayOf(v.valid_end as string));
  const extra = opts.extraValidDays ?? [];
  const lo = min([...starts, ...extra]) ?? 0;
  let hi = max([...starts, ...ends, ...extra]) ?? lo + 30;
  const span = Math.max(hi - lo, 30);
  const pad = Math.max(7, Math.round(span * 0.08));
  const domain: [number, number] = [lo - pad, hi + pad * 2];
  hi = domain[1];
  const xs = scaleLinear().domain(domain).range([box.left, box.right]);
  // Coordinates snap to 1/8 unit: binary fractions add exactly, so a closed end and the
  // next start stay equal after x + width, and edges render crisp.
  const x = (d: number) => snap(xs(d));

  // Transaction axis: band index per distinct commit time.
  const commits = Array.from(
    new Set(sorted.flatMap((v) => (v.tx_end === null ? [v.tx_start] : [v.tx_start, v.tx_end]))),
  ).sort((a, b) => a - b);
  const n = commits.length;
  const pos = (t: number): number => {
    if (n === 0) return 0;
    if (t < commits[0]) return -0.5;
    for (let i = 0; i < n - 1; i++) {
      if (t >= commits[i] && t < commits[i + 1]) return i + (t - commits[i]) / (commits[i + 1] - commits[i]);
    }
    return t === commits[n - 1] ? n - 1 : n - 0.5; // after the last commit: the open band
  };
  const yPos = scaleLinear().domain([-0.75, n]).range([box.bottom, box.top]);
  const y = (t: number) => snap(yPos(pos(t)));

  const rects: VersionRect[] = sorted.map((v, i) => ({
    version: v,
    ordinal: i + 1,
    x1: x(dayOf(v.valid_start)),
    x2: v.valid_end === null ? box.right : x(dayOf(v.valid_end)),
    yStart: y(v.tx_start),
    yEnd: v.tx_end === null ? box.top : y(v.tx_end),
    openValid: v.valid_end === null,
    openTx: v.tx_end === null,
    superseded: v.tx_end !== null,
  }));

  const validTicks = Array.from(new Set([...starts, ...ends])).sort((a, b) => a - b);
  return { rects, box, validDomain: domain, x, y, validTicks, txTicks: commits };
}
