// Experiment view of the Results screen (Prompt 20, ADR-31): cells of E1-E6 from the bridge's
// GET /api/results/{E}/cells, each the median of three runs with the min-max range. A censored
// cell (fewer than half the requests completed by T_max) is drawn as "> T_max", never a number.
import { useEffect, useMemo, useState } from 'react';
import { AlertTriangle, BarChart3 } from 'lucide-react';
import { scaleLinear, scaleLog } from 'd3-scale';
import { ApiError, api } from '../lib/api';
import {
  aggText,
  chartGroups,
  experimentCaption,
  factorOf,
  fmtValue,
  metaOf,
  metricOf,
  METRICS,
  seriesLines,
  type Cell,
  type CellList,
} from '../lib/experiments';
import { fmtInt, fmtPow10Us, fmtUs, logTicks } from '../lib/results';
import { ChartTip, Figure, Legend, useWidth, type Tip } from './resultsParts';

const CFG_COLOR: Record<string, string> = { A: 'var(--cfg-a)', B: 'var(--cfg-b)', C: 'var(--cfg-c)', D: 'var(--cfg-d)' };
const CFG_TEXT: Record<string, string> = {
  A: 'A: encryption off, background cleanup',
  B: 'B: encryption on, background cleanup',
  C: 'C: encryption off, prioritized cleanup',
  D: 'D: encryption on, prioritized cleanup',
};
const CHIP = 'Experiment, measured';

function CellChart({ exp, cells, metricKey }: { exp: string; cells: Cell[]; metricKey: string }) {
  const [ref, width] = useWidth<HTMLDivElement>();
  const [tip, setTip] = useState<Tip | null>(null);
  const metric = metricOf(metricKey);
  const groups = useMemo(() => chartGroups(exp, cells, metricKey), [exp, cells, metricKey]);
  const vals = groups.flatMap((g) => g.bars.flatMap((b) => (b.agg && !b.agg.over_tmax ? [b.agg.median, b.agg.min, b.agg.max] : []))).filter((v): v is number => v !== null && v > 0);
  const anyOver = groups.some((g) => g.bars.some((b) => b.agg?.over_tmax));
  const tmaxUs = Math.max(...cells.flatMap((c) => c.runs.map((r) => r.tmax_s)), 600) * 1e6;
  const M = { l: 70, r: 16, t: 14, b: 56 };
  const H = 300;
  const plotTop = M.t + (anyOver ? 22 : 0);
  let y: (v: number) => number;
  let ticks: number[];
  const hiAll = Math.max(...vals, anyOver && metric.unit === 'us' ? tmaxUs : 1, 1);
  const useLog = metric.log && hiAll / Math.max(1, Math.min(...vals, hiAll)) > 20; // narrow ranges: linear from 0
  if (useLog) {
    const hi = hiAll;
    ticks = logTicks(Math.max(1, Math.min(...vals, hi)), hi);
    const s = scaleLog().domain([ticks[0], ticks[ticks.length - 1]]).range([H - M.b, plotTop]).clamp(true);
    y = (v) => s(Math.max(ticks[0], v));
  } else {
    const hi = Math.max(...vals, metric.unit === 'fraction' ? 1 : 0, 1e-9);
    const s = scaleLinear().domain([0, hi]).nice(5).range([H - M.b, plotTop]);
    ticks = s.ticks(5);
    y = (v) => s(v);
  }
  const n = groups.reduce((k, g) => k + g.bars.length, 0);
  const plotW = Math.max(10, width - M.l - M.r);
  const gap = 18;
  const barW = Math.max(6, Math.min(44, (plotW - gap * groups.length) / Math.max(1, n)));
  let x = M.l + gap / 2;
  const tickText = (t: number) => (metric.unit === 'us' ? fmtPow10Us(t) : fmtValue(t, metric.unit));
  return (
    <div className="chart" ref={ref}>
      {width > 0 && groups.length > 0 && (
        <svg className="results-svg" width={width} height={H} role="list" aria-label={`${metric.label}, by cell`}>
          {ticks.map((t) => (
            <g key={t} className="tick">
              <line x1={M.l} x2={width - M.r} y1={y(t)} y2={y(t)} />
              <text x={M.l - 8} y={y(t) + 4} textAnchor="end">
                {tickText(t)}
              </text>
            </g>
          ))}
          {anyOver && (
            <text className="over-label" x={M.l} y={M.t + 10}>
              Hatched: over T_max ({fmtInt(tmaxUs / 1e6)} s), censored; no number exists
            </text>
          )}
          {groups.map((g, gi) => {
            const gx = x;
            const els = g.bars.map((b, bi) => {
              const bx = gx + bi * barW;
              const a = b.agg;
              const over = !!a?.over_tmax;
              const top = over ? plotTop : a && a.median !== null ? y(a.median) : H - M.b;
              const body = (
                <>
                  <b>
                    {g.label} · config {b.config}
                  </b>
                  <span>{CFG_TEXT[b.config]}</span>
                  <span className="tip-row">
                    {metric.label}: <span className="mono">{aggText(a, metric.unit, tmaxUs / 1e6)}</span>
                  </span>
                  <span className="tip-row">
                    runs <span className="mono">{b.cell.valid_runs} valid of {b.cell.runs.length}</span>
                  </span>
                  <span className="tip-row">
                    erasures completed{' '}
                    <span className="mono">{b.cell.runs.map((r) => `${fmtInt(r.completed)}/${fmtInt(r.requests)}`).join(', ')}</span>
                  </span>
                </>
              );
              const open = () => setTip({ x: bx + barW, y: top, body });
              return (
                <g
                  key={b.config}
                  className="bar-group"
                  tabIndex={0}
                  role="listitem"
                  aria-label={`${g.label}, config ${b.config}: ${aggText(a, metric.unit, tmaxUs / 1e6)}`}
                  onMouseEnter={open}
                  onFocus={open}
                  onMouseLeave={() => setTip(null)}
                  onBlur={() => setTip(null)}
                  style={{ ['--i' as string]: gi }}
                >
                  <rect className="hit" x={bx} y={plotTop} width={barW} height={H - M.b - plotTop} />
                  {a && (over || a.median !== null) && (
                    <rect
                      className={'grow' + (over ? ' over-tmax' : '')}
                      x={bx + 1}
                      y={top}
                      width={barW - 2}
                      height={Math.max(2, H - M.b - top)}
                      fill={over ? 'url(#hatch-over)' : CFG_COLOR[b.config]}
                      stroke={over ? CFG_COLOR[b.config] : 'none'}
                    />
                  )}
                  {a && !over && a.min !== null && a.max !== null && a.runs > 1 && (
                    <g className="whisker">
                      <line x1={bx + barW / 2} x2={bx + barW / 2} y1={y(a.min)} y2={y(a.max)} />
                      <line x1={bx + barW / 2 - 4} x2={bx + barW / 2 + 4} y1={y(a.min)} y2={y(a.min)} />
                      <line x1={bx + barW / 2 - 4} x2={bx + barW / 2 + 4} y1={y(a.max)} y2={y(a.max)} />
                    </g>
                  )}
                  {!a && (
                    <text className="na" x={bx + barW / 2} y={H - M.b - 6} textAnchor="middle">
                      —
                    </text>
                  )}
                  <text className="bar-cfg" x={bx + barW / 2} y={H - M.b + 16} textAnchor="middle">
                    {b.config}
                  </text>
                </g>
              );
            });
            x += g.bars.length * barW + gap;
            return (
              <g key={g.key}>
                {els}
                <text className="group-label" x={gx + (g.bars.length * barW) / 2} y={H - M.b + 38} textAnchor="middle">
                  {g.label}
                </text>
              </g>
            );
          })}
          <defs>
            <pattern id="hatch-over" width="6" height="6" patternUnits="userSpaceOnUse" patternTransform="rotate(45)">
              <rect width="6" height="6" fill="var(--hatch-bg)" />
              <line x1="0" y1="0" x2="0" y2="6" stroke="var(--hatch-line)" strokeWidth="2" />
            </pattern>
          </defs>
        </svg>
      )}
      <Legend items={[...new Set(cells.map((c) => c.params.config))].sort().map((c) => ({ label: CFG_TEXT[c], color: CFG_COLOR[c] }))} />
      <ChartTip tip={tip} width={width} />
    </div>
  );
}

function SeriesChart({ cells }: { cells: Cell[] }) {
  const [ref, width] = useWidth<HTMLDivElement>();
  const [field, setField] = useState<'read_current_p95' | 'correct_p95'>('read_current_p95');
  const [tip, setTip] = useState<Tip | null>(null);
  const lines = useMemo(() => seriesLines(cells, field), [cells, field]);
  const all = lines.flatMap((l) => l.points);
  const M = { l: 70, r: 16, t: 12, b: 40 };
  const H = 280;
  const ts = all.map((p) => p.t);
  const x = scaleLinear()
    .domain([Math.min(-1, ...ts), Math.max(1, ...ts)])
    .range([M.l, Math.max(M.l + 10, width - M.r)]);
  const ticks = all.length ? logTicks(Math.max(1, Math.min(...all.map((p) => p.v))), Math.max(...all.map((p) => p.v))) : [1, 10];
  const y = scaleLog().domain([ticks[0], ticks[ticks.length - 1]]).range([H - M.b, M.t]).clamp(true);
  return (
    <div className="chart" ref={ref}>
      <div className="seg-toggle" role="radiogroup" aria-label="Operation">
        {(
          [
            ['read_current_p95', 'read_current p95'],
            ['correct_p95', 'correct p95'],
          ] as const
        ).map(([k, l]) => (
          <button key={k} className={'btn sm' + (field === k ? ' primary' : ' ghost')} role="radio" aria-checked={field === k} onClick={() => setField(k)}>
            {l}
          </button>
        ))}
      </div>
      {width > 0 && all.length > 0 && (
        <svg className="results-svg" width={width} height={H} role="img" aria-label={`${field.replace('_p95', '')} p95 per second around the erasure burst`}>
          {ticks.map((t) => (
            <g key={t} className="tick">
              <line x1={M.l} x2={width - M.r} y1={y(t)} y2={y(t)} />
              <text x={M.l - 8} y={y(t) + 4} textAnchor="end">
                {fmtPow10Us(t)}
              </text>
            </g>
          ))}
          {x.ticks(8).map((t) => (
            <text key={t} className="tick-x" x={x(t)} y={H - M.b + 18} textAnchor="middle">
              {t} s
            </text>
          ))}
          <line className="burst-mark" x1={x(0)} x2={x(0)} y1={M.t} y2={H - M.b} />
          <text className="burst-label" x={x(0) + 4} y={M.t + 10}>
            first erasure request
          </text>
          {lines.map((l) => (
            <polyline
              key={l.config}
              className="series"
              fill="none"
              stroke={CFG_COLOR[l.config]}
              strokeWidth={2}
              points={l.points.map((p) => `${x(p.t)},${y(Math.max(ticks[0], p.v))}`).join(' ')}
              tabIndex={0}
              aria-label={`config ${l.config}: ${l.points.length} one-second windows`}
              onFocus={() =>
                setTip({
                  x: x(0),
                  y: M.t + 20,
                  body: (
                    <>
                      <b>config {l.config}</b>
                      <span>{CFG_TEXT[l.config]}</span>
                      <span className="tip-row">
                        max p95 <span className="mono">{fmtUs(Math.max(...l.points.map((p) => p.v)))}</span>
                      </span>
                    </>
                  ),
                })
              }
              onBlur={() => setTip(null)}
            />
          ))}
          <text className="axis-x" x={(M.l + width - M.r) / 2} y={H - 6} textAnchor="middle">
            seconds since the first erasure request (median of the cell's runs per window)
          </text>
        </svg>
      )}
      <Legend items={lines.map((l) => ({ label: CFG_TEXT[l.config], color: CFG_COLOR[l.config] }))} />
      <ChartTip tip={tip} width={width} />
    </div>
  );
}

export function ExperimentView({ exp, reload }: { exp: string; reload: number }) {
  const meta = metaOf(exp);
  const [data, setData] = useState<CellList | null>(null);
  const [err, setErr] = useState<ApiError | null>(null);
  const [metric, setMetric] = useState(meta.metric);
  useEffect(() => setMetric(metaOf(exp).metric), [exp]);
  useEffect(() => {
    let live = true;
    setData(null);
    setErr(null);
    api
      .resultCells(exp)
      .then((d) => live && setData(d))
      .catch((e: unknown) => live && setErr(e instanceof ApiError ? e : new ApiError(0, 'ERROR', String(e))));
    return () => {
      live = false;
    };
  }, [exp, reload]);

  if (err && err.status === 404 && err.code === 'NO_RESULTS') {
    return (
      <section className="card">
        <div className="empty results-empty">
          <BarChart3 aria-hidden="true" />
          <h3>No measured runs for {exp} yet</h3>
          <p>
            {exp}: {meta.question} The screen shows only runs that <span className="mono">fl_bench</span> wrote; it never draws sample data. Runs appear here as{' '}
            <span className="mono">scripts/run_all.sh</span> finishes them; press Reload.
          </p>
          <p className="faint">Bridge answer: {err.message}</p>
        </div>
      </section>
    );
  }
  if (err)
    return (
      <div className="banner red" role="alert">
        <AlertTriangle aria-hidden="true" />
        <span>
          <b>Cannot read {exp}.</b> {err.message}
        </span>
      </div>
    );
  if (!data)
    return (
      <div className="card" aria-busy="true" aria-label={`Loading ${exp}`}>
        <div className="skeleton" style={{ height: 18, width: '30%' }} />
        <div className="skeleton" style={{ height: 160, marginTop: 16 }} />
      </div>
    );

  const cells = Array.isArray(data.cells) ? data.cells : [];
  const caption = experimentCaption(exp, cells);
  const invalid = cells.reduce((k, c) => k + c.runs.length - c.valid_runs, 0);
  const runs = cells.reduce((k, c) => k + c.runs.length, 0);
  return (
    <div className="results-grid">
      <div className="banner gray run-banner wide">
        <BarChart3 aria-hidden="true" />
        <span>
          <b>
            {exp}. {meta.question}
          </b>
          <br />
          Varies: {meta.varies}. {fmtInt(cells.length)} cells, {fmtInt(runs)} runs
          {invalid ? `, ${invalid} invalid (kept, marked)` : ', all valid'}. Each value is the median of the cell's runs with the min–max range.
        </span>
      </div>
      {exp === 'E5' && (
        <Figure id="fig-e5" wide title="Foreground p95 per second around the burst" caption={caption} chip={CHIP} note="Nearest-rank p95 per one-second window, measured phase; each point is the median of the cell's runs. The no-burst cells have no burst, so no line.">
          <SeriesChart cells={cells} />
        </Figure>
      )}
      <Figure
        id="fig-cells"
        wide
        title={metricOf(metric).label}
        caption={caption}
        chip={CHIP}
        note="Bar: median of the cell's runs; whisker: min–max. Latency scales are logarithmic when the values span more than 20×, otherwise linear from zero. Censored cells (fewer than half of the erasures completed by T_max) are hatched and have no number."
      >
        <label className="metric-pick">
          Metric{' '}
          <select value={metric} onChange={(e) => setMetric(e.target.value)}>
            {METRICS.map((m) => (
              <option key={m.key} value={m.key}>
                {m.label}
              </option>
            ))}
          </select>
        </label>
        <CellChart exp={exp} cells={cells} metricKey={metric} />
      </Figure>
      <section className="card wide" aria-labelledby="cells-title">
        <div className="section-head">
          <h2 id="cells-title">Cells</h2>
          <span className="chip">{cells.length}</span>
          <span className="faint mono">{caption}</span>
        </div>
        <div className="table-wrap">
          <table className="versions runs-table cells-table">
            <thead>
              <tr>
                <th scope="col">Config</th>
                <th scope="col">Cell</th>
                <th scope="col">Subjects</th>
                <th scope="col">Runs valid</th>
                <th scope="col">Erasures completed</th>
                <th scope="col">Managed-file latency</th>
                <th scope="col">Access removal</th>
                <th scope="col">read_current p95</th>
                <th scope="col">correct p95</th>
                <th scope="col">Write amp.</th>
                <th scope="col">Deadline misses</th>
              </tr>
            </thead>
            <tbody>
              {cells.map((c) => {
                const req = c.runs[0]?.requests ?? 0;
                return (
                  <tr key={c.cell}>
                    <td className="mono">
                      <span className="swatch" style={{ background: CFG_COLOR[c.params.config] }} aria-hidden="true" /> {c.params.config}
                    </td>
                    <td>{factorOf(exp, c.params).label}</td>
                    <td className="mono">{fmtInt(c.params.subjects)}</td>
                    <td className="mono">
                      {c.valid_runs} / {c.runs.length}
                    </td>
                    <td className="mono">{req ? c.runs.map((r) => `${fmtInt(r.completed)}/${fmtInt(r.requests)}`).join(', ') : 'no erasure'}</td>
                    <td className={'mono' + (c.agg.managed_median_us?.over_tmax ? ' over-cell' : '')}>{req ? aggText(c.agg.managed_median_us, 'us', c.runs[0]?.tmax_s) : '—'}</td>
                    <td className="mono">{req ? aggText(c.agg.access_median_us, 'us') : '—'}</td>
                    <td className="mono">{aggText(c.agg['all.read_current.p95'], 'us')}</td>
                    <td className="mono">{aggText(c.agg['all.correct.p95'], 'us')}</td>
                    <td className="mono">{aggText(c.agg.write_amplification, 'ratio')}</td>
                    <td className="mono">{c.agg.deadline_missed ? aggText(c.agg.deadline_missed, 'count') : '—'}</td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        </div>
        {Array.isArray(data.deferred) && data.deferred.length > 0 && (
          <p className="faint">Deferred (future work, not part of this submission; ADR-33): {data.deferred.join(', ')}</p>
        )}
        {(data.skipped ?? []).length > 0 && <p className="faint">Not shown (not a run_all cell name, or unreadable): {data.skipped.join(', ')}</p>}
      </section>
    </div>
  );
}
