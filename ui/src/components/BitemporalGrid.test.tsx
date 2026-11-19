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
