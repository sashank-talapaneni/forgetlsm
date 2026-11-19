import { describe, expect, it } from 'vitest';
import { layoutVersions } from './geometry';
import { MICROS_PER_DAY, toDay } from './dates';
import type { Version } from './api';

const D = (s: string) => toDay(s)! * MICROS_PER_DAY;
const ver = (id: string, vs: string, ve: string | null, ts: number, te: number | null, payload = 'x'): Version => ({
  record_id: '460482969600000000',
  version_id: id,
  valid_start: vs,
  valid_end: ve,
  tx_start: ts,
  tx_end: te,
  payload,
});

// The spec section 4 example as the engine returns it after the correction:
// v1 [01-01, open) recorded [03-01 day 1, t_corr), then v2 [01-01, 03-01) and
// v3 [03-01, open), both recorded [t_corr, open).
const T0 = D('2027-01-01');
const TC = D('2027-03-10');
const corrected = [
  ver('460482969600000000', '2027-01-01', null, T0, TC, '{"value":9.2}'),
  ver('460482969600000512', '2027-01-01', '2027-03-01', TC, null, '{"value":9.2}'),
  ver('460482969600000768', '2027-03-01', null, TC, null, '{"value":9.5}'),
];

describe('layoutVersions: half-open intervals', () => {
  const L = layoutVersions(corrected);
  const [v1, v2, v3] = L.rects;

  it('orders versions by transaction start, then valid start', () => {
    expect(L.rects.map((r) => r.ordinal)).toEqual([1, 2, 3]);
    expect(v2.version.valid_end).toBe('2027-03-01');
  });

  it('draws a closed valid end exactly where the next interval starts: shared edge, no overlap', () => {
    expect(v2.x2).toBe(v3.x1);
    expect(v2.x2).toBe(L.x(toDay('2027-03-01')!));
    expect(v2.openValid).toBe(false);
  });

  it('runs open ends to the plot edge and flags them', () => {
    expect(v3.openValid).toBe(true);
    expect(v3.x2).toBe(L.box.right);
    expect(v3.openTx).toBe(true);
    expect(v3.yEnd).toBe(L.box.top);
  });

  it('marks the corrected version superseded, ending exactly where its replacements start', () => {
    expect(v1.superseded).toBe(true);
    expect(v2.superseded || v3.superseded).toBe(false);
    expect(v1.yEnd).toBe(v2.yStart);
    expect(v1.yEnd).toBe(v3.yStart);
    expect(v1.yStart).toBeGreaterThan(v1.yEnd); // SVG y grows downward: later = higher up
  });

  it('keeps every rectangle inside the plot box with positive size', () => {
    for (const r of L.rects) {
      expect(r.x2).toBeGreaterThan(r.x1);
      expect(r.yStart).toBeGreaterThan(r.yEnd);
      expect(r.x1).toBeGreaterThanOrEqual(L.box.left);
      expect(r.x2).toBeLessThanOrEqual(L.box.right);
      expect(r.yEnd).toBeGreaterThanOrEqual(L.box.top);
      expect(r.yStart).toBeLessThanOrEqual(L.box.bottom);
    }
  });

  it('keeps commits of the same day apart and in order', () => {
    const same = [ver('1', '2027-01-01', null, T0, T0 + 1), ver('2', '2027-01-01', null, T0 + 1, null)];
    const S = layoutVersions(same);
    expect(S.rects[0].yEnd).toBe(S.rects[1].yStart);
    expect(S.rects[0].yStart - S.rects[0].yEnd).toBeGreaterThan(20);
  });

  it('places a transaction time between commits proportionally and later ones in the open band', () => {
    expect(L.y(T0)).toBeGreaterThan(L.y((T0 + TC) / 2));
    expect(L.y((T0 + TC) / 2)).toBeGreaterThan(L.y(TC));
    expect(L.y(TC + 1)).toBeLessThan(L.y(TC));
    expect(L.y(TC + 1)).toBeGreaterThan(L.box.top);
    expect(L.y(T0 - 1)).toBeGreaterThan(L.y(T0)); // before anything was recorded
  });

  it('widens the valid axis to include the as-of day', () => {
    const W = layoutVersions(corrected, { extraValidDays: [toDay('2028-01-01')!] });
    expect(W.validDomain[1]).toBeGreaterThan(toDay('2028-01-01')!);
  });
});
