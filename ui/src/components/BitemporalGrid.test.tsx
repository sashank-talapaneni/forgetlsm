import { describe, expect, it } from 'vitest';
import { render } from '@testing-library/react';
import { BitemporalGrid } from './BitemporalGrid';
import { MICROS_PER_DAY, toDay } from '../lib/dates';
import type { Version } from '../lib/api';

const D = (s: string) => toDay(s)! * MICROS_PER_DAY;
const v = (id: string, vs: string, ve: string | null, ts: number, te: number | null, value: number): Version => ({
  record_id: '460482969600000000', version_id: id, valid_start: vs, valid_end: ve, tx_start: ts, tx_end: te,
  payload: JSON.stringify({ field: 'cgpa', value }),
});
const versions = [
  v('460482969600000000', '2027-01-01', null, D('2027-01-01'), D('2027-03-10'), 9.2),
  v('460482969600000512', '2027-01-01', '2027-03-01', D('2027-03-10'), null, 9.2),
  v('460482969600000768', '2027-03-01', null, D('2027-03-10'), null, 9.5),
];
const num = (el: Element, a: string) => Number(el.getAttribute(a));

describe('BitemporalGrid', () => {
  it('draws one rectangle per version with string ids, current and superseded marked', () => {
    const { container, getByTestId } = render(<BitemporalGrid versions={versions} label="CGPA" />);
    expect(container.querySelectorAll('g.ver')).toHaveLength(3);
    expect(getByTestId('ver-460482969600000000')).toHaveClass('superseded');
    expect(getByTestId('ver-460482969600000512')).toHaveClass('current');
    expect(container.querySelector('svg')!.getAttribute('aria-label')).toContain('valid time across');
  });

  it('draws included starts solid and excluded ends dashed; open ends get an arrow', () => {
    const { getByTestId } = render(<BitemporalGrid versions={versions} label="CGPA" />);
    const closed = getByTestId('ver-460482969600000512'); // valid [01-01, 03-01), tx open
    expect(closed.querySelectorAll('line.edge-in')).toHaveLength(2);
    expect(closed.querySelectorAll('line.edge-out')).toHaveLength(1); // the excluded valid end
    expect(closed.querySelectorAll('line.open')).toHaveLength(1); // transaction time still open
    const old = getByTestId('ver-460482969600000000'); // valid open, tx closed
    expect(old.querySelectorAll('line.edge-out')).toHaveLength(1);
    expect(old.querySelector('line.open')!.getAttribute('marker-end')).toBe('url(#arrow)');
  });

  it('puts the excluded end of [01-01, 03-01) on the included start of [03-01, open)', () => {
    const { getByTestId } = render(<BitemporalGrid versions={versions} label="CGPA" />);
    const a = getByTestId('ver-460482969600000512').querySelector('rect')!;
    const b = getByTestId('ver-460482969600000768').querySelector('rect')!;
    expect(num(a, 'x') + num(a, 'width')).toBe(num(b, 'x'));
    expect(getByTestId('ver-460482969600000512').querySelector('line.edge-out')!.getAttribute('x1')).toBe(b.getAttribute('x'));
  });

  it('stacks the superseded version directly below its replacements in transaction time', () => {
    const { getByTestId } = render(<BitemporalGrid versions={versions} label="CGPA" />);
    const old = getByTestId('ver-460482969600000000').querySelector('rect')!;
    const neu = getByTestId('ver-460482969600000768').querySelector('rect')!;
    expect(num(old, 'y')).toBe(num(neu, 'y') + num(neu, 'height'));
  });

  it('highlights exactly the versions the engine returned and draws the as-of crosshair', () => {
    const { container, getByTestId } = render(
      <BitemporalGrid
        versions={versions}
        label="CGPA"
        highlight={new Set(['460482969600000000'])}
        asOf={{ v: '2027-03-05', kUs: D('2027-03-06') }}
      />,
    );
    expect(container.querySelectorAll('g.ver.hit')).toHaveLength(1);
    expect(getByTestId('ver-460482969600000000')).toHaveClass('hit');
    expect(container.querySelector('.crosshair circle')).not.toBeNull();
  });

  it('labels same-day commits apart', () => {
    const t = D('2027-01-01');
    const { container } = render(
      <BitemporalGrid
        versions={[v('1', '2027-01-01', null, t, t + 1, 1), v('2', '2027-01-01', null, t + 1, null, 2)]}
        label="x"
      />,
    );
    const labels = Array.from(container.querySelectorAll('.ticks text')).map((n) => n.textContent);
    expect(labels).toContain('2027-01-01');
    expect(labels).toContain('01-01 +1 µs');
  });
});

import { fitLabel, spaced } from './BitemporalGrid';

describe('long labels and crowded ticks', () => {
  it('truncates a label to the rectangle width with an ellipsis, or drops it when there is no room', () => {
    expect(fitLabel('#1 · 9.2', 300)).toBe('#1 · 9.2');
    const long = '#1 · meet the programme advisor about the thesis plan';
    const fit = fitLabel(long, 190)!;
    expect(fit.length).toBe(20);
    expect(fit.endsWith('…')).toBe(true);
    expect(fitLabel(long, 30)).toBeNull();
  });

  it('keeps a minimum gap between tick labels and stops before the open label', () => {
    expect(spaced([0, 50, 120, 130, 300], 96, 400)).toEqual([true, false, true, false, true]);
    expect(spaced([0, 500], 96, 400)).toEqual([true, false]);
  });

  it('draws a long payload label truncated, with the full text in the tooltip', () => {
    const t = D('2027-01-01');
    const note = { ...v('9', '2027-01-01', '2027-01-20', t, null, 0), payload: JSON.stringify({ text: 'meet the programme advisor about the thesis plan and the internship' }) };
    const { container } = render(<BitemporalGrid versions={[note]} label="note" />);
    const label = container.querySelector('.vlabel')!.textContent!;
    expect(label.endsWith('…')).toBe(true);
    expect(container.querySelector('g.ver title')!.textContent).toContain('valid [2027-01-01, 2027-01-20)');
  });
});

import { placeLabel } from './BitemporalGrid';

describe('version labels and the as-of crosshair (Prompt 18)', () => {
  const band = { x1: 100, x2: 900, top: 20, bottom: 120, right: 860 };
  it('stays at its usual place when the crosshair misses it', () => {
    expect(placeLabel(band, 80, null)).toEqual({ x: 124, y: 109, halo: false });
    expect(placeLabel(band, 80, { x: 600, y: 60 })).toEqual({ x: 124, y: 109, halo: false });
  });
  it('moves right of the vertical line when it would cross the label', () => {
    const p = placeLabel(band, 80, { x: 150, y: 60 });
    expect(p.x).toBe(164);
    expect(p.halo).toBe(false);
  });
  it('moves left when there is no room on the right', () => {
    const p = placeLabel({ ...band, x1: 700 }, 80, { x: 800, y: 60 });
    expect(p.x).toBe(800 - 14 - 80);
  });
  it('moves to the top of the band when the horizontal line runs through it, and uses a halo as a last resort', () => {
    expect(placeLabel(band, 80, { x: 600, y: 105 }).y).toBe(42);
    const tight = placeLabel({ x1: 100, x2: 200, top: 20, bottom: 50, right: 190 }, 80, { x: 140, y: 40 });
    expect(tight.halo).toBe(true);
  });
});
