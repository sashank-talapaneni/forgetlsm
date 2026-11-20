import { useEffect, useLayoutEffect, useMemo, useRef, useState, type KeyboardEvent, type ReactNode } from 'react';
import { AlertTriangle, BarChart3, FlaskConical, RefreshCw } from 'lucide-react';
import { scaleLinear, scaleLog } from 'd3-scale';
import { ApiError, api } from '../lib/api';
import {
  STEPS,
  defaultRun,
  fmtBytes,
  fmtInt,
  fmtPow10Us,
  fmtUs,
  ganttRows,
  latencyRows,
  logTicks,
  lsmShape,
  opLabel,
  resultsView,
  runLabelText,
  stepStats,
  writeParts,
  type GanttRow,
  type RunDetail,
  type RunList,
  type StepKey,
} from '../lib/results';

const EXPERIMENT = 'PILOT';
const SEG_VAR: Record<StepKey, string> = {
  eligibility: 'var(--seg-eligibility)',
  block: 'var(--seg-block)',
  key: 'var(--seg-key)',
  tombstone: 'var(--seg-tombstone)',
  cleanup: 'var(--seg-cleanup)',
};

/** Width of an element, kept current with a ResizeObserver. */
function useWidth<T extends HTMLElement>(): [React.RefObject<T>, number] {
  const ref = useRef<T>(null);
  const [w, setW] = useState(0);
  useLayoutEffect(() => {
    const el = ref.current;
    if (!el) return;
    setW(el.clientWidth);
    if (typeof ResizeObserver === 'undefined') return;
    const ro = new ResizeObserver(() => setW(el.clientWidth));
    ro.observe(el);
    return () => ro.disconnect();
  }, []);
  return [ref, w];
}

interface Tip {
  x: number;
  y: number;
  body: ReactNode;
}

/** A tooltip inside a figure, placed at a point in the figure's own coordinates. */
function ChartTip({ tip, width }: { tip: Tip | null; width: number }) {
  if (!tip) return null;
  const left = Math.min(Math.max(8, tip.x + 14), Math.max(8, width - 300));
  return (
    <div className="chart-tip" role="status" style={{ left, top: tip.y + 14 }}>
      {tip.body}
    </div>
  );
}

function Figure({
  id,
  title,
  caption,
  note,
  children,
  wide,
}: {
  id: string;
  title: string;
  caption: string;
  note?: ReactNode;
  children: ReactNode;
  wide?: boolean;
}) {
  return (
    <figure className={'card fig' + (wide ? ' wide' : '')} aria-labelledby={`${id}-title`}>
      <div className="fig-head">
        <h2 id={`${id}-title`}>{title}</h2>
        <span className="chip pilot">
          <FlaskConical aria-hidden="true" /> Pilot run, measured
        </span>
      </div>
      <figcaption className="fig-label mono">{caption}</figcaption>
      {children}
      {note && <p className="fig-note faint">{note}</p>}
    </figure>
  );
}

function Legend({ items }: { items: { label: string; color: string; dashed?: boolean }[] }) {
  return (
    <ul className="fig-legend" aria-label="Legend">
      {items.map((i) => (
        <li key={i.label}>
          <span className={'swatch' + (i.dashed ? ' dashed' : '')} style={{ background: i.color }} aria-hidden="true" />
          {i.label}
        </li>
      ))}
    </ul>
  );
}

// ---------- erasure timeline (gantt) ----------

function segmentLines(r: GanttRow) {
  return (
    <>
      <b>
        Request {r.request_id} · {r.state}
        {r.censored ? ' (censored)' : ''}
      </b>
      <span className="mono">requested at +{fmtUs(r.start)}</span>
      {r.segments.map((s) => (
        <span key={s.step} className="tip-row">
          <i style={{ background: SEG_VAR[s.step] }} aria-hidden="true" />
          {STEPS.find((x) => x.key === s.step)!.label}
          <span className="mono">{s.open ? `≥ ${fmtUs(s.end - s.start)} (not finished)` : fmtUs(s.end - s.start)}</span>
        </span>
      ))}
    </>
  );
}

function ErasureTimeline({ d }: { d: RunDetail }) {
  const [ref, width] = useWidth<HTMLDivElement>();
  const g = useMemo(() => ganttRows(d.timeline), [d]);
  const [active, setActive] = useState<number | null>(null);
  const [tip, setTip] = useState<Tip | null>(null);
  const n = g.rows.length;
  const rowH = n ? Math.min(14, 300 / n) : 0;
  const M = { l: 56, r: 16, t: 8, b: 34 };
  const H = M.t + n * rowH + M.b;
  const x = scaleLinear().domain([0, Math.max(1, g.end)]).range([M.l, Math.max(M.l + 10, width - M.r)]).nice();
  const ticks = x.ticks(8);
  const show = (i: number, px?: number) => {
    const r = g.rows[i];
    setActive(i);
    setTip({ x: px ?? x(r.start), y: M.t + i * rowH, body: segmentLines(r) });
  };
  const onMove = (e: React.MouseEvent<SVGSVGElement>) => {
    const box = e.currentTarget.getBoundingClientRect();
    const i = Math.floor((e.clientY - box.top - M.t) / rowH);
    if (i >= 0 && i < n) show(i, e.clientX - box.left);
    else {
      setActive(null);
      setTip(null);
    }
  };
  const onKey = (e: KeyboardEvent<SVGSVGElement>) => {
    if (!n) return;
    const step = e.key === 'PageDown' || e.key === 'PageUp' ? 10 : 1;
    if (e.key === 'ArrowDown' || e.key === 'PageDown') show(Math.min(n - 1, (active ?? -1) + step));
    else if (e.key === 'ArrowUp' || e.key === 'PageUp') show(Math.max(0, (active ?? 1) - step));
    else if (e.key === 'Home') show(0);
    else if (e.key === 'End') show(n - 1);
    else if (e.key === 'Escape') {
      setActive(null);
      setTip(null);
      return;
    } else return;
    e.preventDefault();
  };
  const minW = 3;
  return (
    <div className="chart" ref={ref}>
      {width > 0 && (
        <svg
          className="results-svg gantt"
          width={width}
          height={H}
          role="group"
          tabIndex={0}
          aria-label={`Erasure timeline, ${n} requests. Use the up and down arrow keys to read each request's steps.`}
          onMouseMove={onMove}
          onMouseLeave={() => {
            setActive(null);
            setTip(null);
          }}
          onKeyDown={onKey}
          onBlur={() => setTip(null)}
        >
          {ticks.map((t) => (
            <g key={t} className="tick" transform={`translate(${x(t)},0)`}>
              <line y1={M.t} y2={M.t + n * rowH} />
              <text y={H - M.b + 18} textAnchor="middle">
                {(t / 1e6).toFixed(t % 1e6 === 0 ? 0 : 1)} s
              </text>
            </g>
          ))}
          <text className="axis-title" x={M.l + (width - M.l - M.r) / 2} y={H - 2} textAnchor="middle">
            seconds since the run's first erasure request
          </text>
          <text className="axis-title" transform={`translate(14,${M.t + (n * rowH) / 2}) rotate(-90)`} textAnchor="middle">
            requests
          </text>
          {g.rows.map((r, i) => (
            <g key={r.seq} className={'gantt-row' + (active === i ? ' active' : '')} style={{ ['--i' as string]: Math.min(i, 60) }}>
              {(() => {
                let drawnEnd = -Infinity;
                return r.segments.map((s) => {
                // short steps are drawn minW wide and pushed right of the previous one, so all five stay visible
                const x0 = Math.max(x(s.start), drawnEnd);
                const w = Math.max(minW, x(s.end) - x0);
                drawnEnd = x0 + w;
                return (
                  <rect
                    key={s.step}
                    x={x0}
                    y={M.t + i * rowH}
                    width={w}
                    height={Math.max(1, rowH - (rowH > 4 ? 1 : 0))}
                    fill={SEG_VAR[s.step]}
                    className={s.open ? 'open' : undefined}
                  />
                );
                });
              })()}
            </g>
          ))}
          {active !== null && (
            <rect className="row-focus" x={M.l - 4} y={M.t + active * rowH - 1} width={width - M.l - M.r + 8} height={rowH + 2} />
          )}
        </svg>
      )}
      <ChartTip tip={tip} width={width} />
    </div>
  );
}

// ---------- step durations (log scale) ----------

function StepDurations({ d }: { d: RunDetail }) {
  const [ref, width] = useWidth<HTMLDivElement>();
  const stats = useMemo(() => stepStats(ganttRows(d.timeline).rows), [d]);
  const [tip, setTip] = useState<Tip | null>(null);
  const M = { l: 176, r: 20, t: 6, b: 34 };
  const band = 34;
  const H = M.t + stats.length * band + M.b;
  const lo = Math.min(...stats.map((s) => Math.max(1, s.median)));
  const hi = Math.max(...stats.map((s) => s.max));
  const ticks = stats.length ? logTicks(lo, hi) : [1, 10];
  const x = scaleLog()
    .domain([ticks[0], ticks[ticks.length - 1]])
    .range([M.l, Math.max(M.l + 10, width - M.r)]);
  return (
    <div className="chart" ref={ref}>
      {width > 0 && (
        <svg className="results-svg" width={width} height={H} role="list" aria-label="Median, 95th percentile and maximum duration of each erasure step">
          {ticks.map((t) => (
            <g key={t} className="tick" transform={`translate(${x(t)},0)`}>
              <line y1={M.t} y2={H - M.b} />
              <text y={H - M.b + 18} textAnchor="middle">
                {fmtPow10Us(t)}
              </text>
            </g>
          ))}
          {stats.map((s, i) => {
            const y = M.t + i * band;
            const body = (
              <>
                <b>{s.label}</b>
                <span>
                  {fmtInt(s.n)} requests finished this step
                </span>
                <span className="tip-row">
                  median <span className="mono">{fmtUs(s.median)}</span>
                </span>
                <span className="tip-row">
                  p95 <span className="mono">{fmtUs(s.p95)}</span>
                </span>
                <span className="tip-row">
                  max <span className="mono">{fmtUs(s.max)}</span>
                </span>
              </>
            );
            const open = () => setTip({ x: x(s.median), y: y + band / 2, body });
            return (
              <g
                key={s.step}
                className="bar-group"
                tabIndex={0}
                role="listitem"
                aria-label={`${s.label}: median ${fmtUs(s.median)}, p95 ${fmtUs(s.p95)}, max ${fmtUs(s.max)}`}
                onMouseEnter={open}
                onFocus={open}
                onMouseLeave={() => setTip(null)}
                onBlur={() => setTip(null)}
                style={{ ['--i' as string]: i }}
              >
                <rect className="hit" x={0} y={y} width={width} height={band} />
                <text className="row-label" x={M.l - 10} y={y + band / 2 + 4} textAnchor="end">
                  {s.label}
                </text>
                <line className="whisker" x1={x(Math.max(ticks[0], s.p95))} x2={x(Math.max(ticks[0], s.max))} y1={y + band / 2} y2={y + band / 2} />
                <rect
                  className="grow"
                  x={M.l}
                  y={y + 8}
                  width={Math.max(2, x(Math.max(ticks[0], s.p95)) - M.l)}
                  height={band - 16}
                  fill={SEG_VAR[s.step]}
                  opacity={0.35}
                />
                <rect className="grow" x={M.l} y={y + 8} width={Math.max(2, x(Math.max(ticks[0], s.median)) - M.l)} height={band - 16} fill={SEG_VAR[s.step]} />
                <line className="max-tick" x1={x(s.max)} x2={x(s.max)} y1={y + 9} y2={y + band - 9} />
              </g>
            );
          })}
        </svg>
      )}
      <ChartTip tip={tip} width={width} />
    </div>
  );
}

// ---------- latency percentiles ----------

function LatencyChart({ d }: { d: RunDetail }) {
  const [ref, width] = useWidth<HTMLDivElement>();
  const rows = useMemo(() => latencyRows(d.latency), [d]);
  const [tip, setTip] = useState<Tip | null>(null);
  const M = { l: 128, r: 20, t: 6, b: 34 };
  const band = 30;
  const H = M.t + rows.length * band + M.b;
  const ticks = rows.length ? logTicks(Math.min(...rows.map((r) => Math.max(1, r.p50))), Math.max(...rows.map((r) => r.p99))) : [1, 10];
  const x = scaleLog()
    .domain([ticks[0], ticks[ticks.length - 1]])
    .range([M.l, Math.max(M.l + 10, width - M.r)]);
  const P = [
    { k: 'p99', label: 'p99', color: 'var(--pct-99)' },
    { k: 'p95', label: 'p95', color: 'var(--pct-95)' },
    { k: 'p50', label: 'median', color: 'var(--pct-50)' },
  ] as const;
  return (
    <div className="chart" ref={ref}>
      {width > 0 && (
        <svg className="results-svg" width={width} height={H} role="list" aria-label="Latency percentiles by operation, measured phase">
          {ticks.map((t) => (
            <g key={t} className="tick" transform={`translate(${x(t)},0)`}>
              <line y1={M.t} y2={H - M.b} />
              <text y={H - M.b + 18} textAnchor="middle">
                {fmtPow10Us(t)}
              </text>
            </g>
          ))}
          {rows.map((r, i) => {
            const y = M.t + i * band;
            const body = (
              <>
                <b>
                  {opLabel(r.op)} <span className="faint mono">{r.op}</span>
                </b>
                <span>{fmtInt(r.count)} operations in the measured phase</span>
                <span className="tip-row">
                  median <span className="mono">{fmtInt(r.p50)} µs</span>
                </span>
                <span className="tip-row">
                  p95 <span className="mono">{fmtInt(r.p95)} µs</span>
                </span>
                <span className="tip-row">
                  p99 <span className="mono">{fmtInt(r.p99)} µs</span>
                </span>
                <span className="tip-row">
                  max <span className="mono">{fmtInt(r.max)} µs</span>
                </span>
              </>
            );
            const open = () => setTip({ x: x(Math.max(ticks[0], r.p95)), y: y + band / 2, body });
            return (
              <g
                key={r.op}
                className="bar-group"
                tabIndex={0}
                role="listitem"
                aria-label={`${opLabel(r.op)}: median ${r.p50} µs, p95 ${r.p95} µs, p99 ${r.p99} µs`}
                onMouseEnter={open}
                onFocus={open}
                onMouseLeave={() => setTip(null)}
                onBlur={() => setTip(null)}
                style={{ ['--i' as string]: i }}
              >
                <rect className="hit" x={0} y={y} width={width} height={band} />
                <text className="row-label" x={M.l - 10} y={y + band / 2 + 4} textAnchor="end">
                  {opLabel(r.op)}
                </text>
                {P.map((p) => (
                  <rect
                    key={p.k}
                    className="grow"
                    x={M.l}
                    y={y + 7}
                    width={Math.max(2, x(Math.max(ticks[0], r[p.k])) - M.l)}
                    height={band - 14}
                    fill={p.color}
                  />
                ))}
              </g>
            );
          })}
        </svg>
      )}
      <Legend items={P.map((p) => ({ label: p.label, color: p.color })).reverse()} />
      <ChartTip tip={tip} width={width} />
    </div>
  );
}

// ---------- write amplification ----------

function WriteChart({ d }: { d: RunDetail }) {
  const [ref, width] = useWidth<HTMLDivElement>();
  const parts = writeParts(d.write);
  const [tip, setTip] = useState<Tip | null>(null);
  const total = parts.reduce((a, b) => a + b.ratio, 0);
  const M = { l: 12, r: 12 };
  const x = scaleLinear().domain([0, Math.max(1, total)]).range([M.l, Math.max(M.l + 10, width - M.r)]).nice();
  const color = { wal: 'var(--wa-wal)', flush: 'var(--wa-flush)', compaction: 'var(--wa-compaction)' };
  let acc = 0;
  return (
    <div className="chart" ref={ref}>
      <div className="wa-big">
        <span className="wa-num mono">{d.write.write_amplification === null ? '—' : d.write.write_amplification.toFixed(1)}×</span>
        <span className="faint">
          bytes RocksDB wrote per logical byte ({fmtBytes(d.write.logical_bytes)} logical, {fmtBytes(parts.reduce((a, b) => a + b.bytes, 0))} written)
        </span>
      </div>
      {width > 0 && (
        <svg className="results-svg" width={width} height={78} role="list" aria-label="Write amplification split into WAL, flush and compaction bytes">
          {x.ticks(6).map((t) => (
            <g key={t} className="tick" transform={`translate(${x(t)},0)`}>
              <line y1={6} y2={44} />
              <text y={62} textAnchor="middle">
                {t}×
              </text>
            </g>
          ))}
          {parts.map((p, i) => {
            const x0 = x(acc);
            acc += p.ratio;
            const w = Math.max(p.ratio > 0 ? 2 : 0, x(acc) - x0);
            const open = () =>
              setTip({
                x: x0 + w / 2,
                y: 30,
                body: (
                  <>
                    <b>{p.label} bytes written</b>
                    <span className="mono">
                      {fmtInt(p.bytes)} B ({fmtBytes(p.bytes)})
                    </span>
                    <span className="mono">{p.ratio.toFixed(2)}× logical bytes</span>
                  </>
                ),
              });
            return (
              <g
                key={p.key}
                className="bar-group"
                tabIndex={0}
                role="listitem"
                aria-label={`${p.label}: ${fmtBytes(p.bytes)}, ${p.ratio.toFixed(2)} times logical bytes`}
                onMouseEnter={open}
                onFocus={open}
                onMouseLeave={() => setTip(null)}
                onBlur={() => setTip(null)}
                style={{ ['--i' as string]: i }}
              >
                <rect className="grow" x={x0} y={10} width={w} height={30} fill={color[p.key]} />
              </g>
            );
          })}
        </svg>
      )}
      <Legend items={parts.map((p) => ({ label: `${p.label} ${p.ratio.toFixed(1)}×`, color: color[p.key] }))} />
      <dl className="fig-facts">
        <div>
          <dt>Compaction read</dt>
          <dd className="mono">{fmtBytes(d.write.compaction_read_bytes)}</dd>
        </div>
        <div>
          <dt>CompactRange calls</dt>
          <dd className="mono">{d.cleanup.compact_range_calls ?? '—'}</dd>
        </div>
        <div>
          <dt>Escalated compactions</dt>
          <dd className="mono">{d.cleanup.escalated_compactions ?? '—'}</dd>
        </div>
      </dl>
      <ChartTip tip={tip} width={width} />
    </div>
  );
}

// ---------- LSM shape ----------

function LsmChart({ d }: { d: RunDetail }) {
  const s = useMemo(() => lsmShape(d.lsm.column_families), [d]);
  return (
    <div className="chart">
      <table className="lsm" aria-label="SST files per level for each column family">
        <thead>
          <tr>
            <th scope="col">Column family</th>
            {Array.from({ length: s.levels }, (_, i) => (
              <th scope="col" key={i}>
                L{i}
              </th>
            ))}
            <th scope="col">Live SST</th>
          </tr>
        </thead>
        <tbody>
          {s.rows.map((r, ri) => (
            <tr key={r.name}>
              <th scope="row" className="mono">
                {r.name}
              </th>
              {r.files.map((f, i) => (
                <td key={i}>
                  <span
                    className={'lsm-cell' + (f ? '' : ' zero')}
                    tabIndex={f ? 0 : -1}
                    style={{ ['--a' as string]: s.maxFiles ? 0.18 + 0.72 * (f / s.maxFiles) : 0, ['--i' as string]: ri * s.levels + i }}
                    data-tip={`${r.name} L${i}: ${f} SST ${f === 1 ? 'file' : 'files'}`}
                    aria-label={`${r.name} level ${i}: ${f} files`}
                  >
                    {f}
                  </span>
                </td>
              ))}
              <td className="mono nowrap" title={`${fmtInt(r.bytes)} bytes, about ${fmtInt(r.keys)} keys`}>
                {fmtBytes(r.bytes)}
              </td>
            </tr>
          ))}
        </tbody>
      </table>
      <p className="fig-note faint">
        Deepest level with files: <b className="mono">L{d.lsm.deepest_level ?? '?'}</b>. Cell shade grows with the file count; levels below the
        deepest one used are not drawn.
      </p>
    </div>
  );
}

// ---------- the screen ----------

export function Results() {
  const [list, setList] = useState<RunList | null>(null);
  const [error, setError] = useState<{ status: number; code: string; message: string } | null>(null);
  const [selected, setSelected] = useState<string | null>(null);
  const [detail, setDetail] = useState<RunDetail | null>(null);
  const [detailError, setDetailError] = useState<string | null>(null);
  const [reload, setReload] = useState(0);

  useEffect(() => {
    let live = true;
    setList(null);
    setError(null);
    api
      .results(EXPERIMENT)
      .then((l) => {
        if (!live) return;
        setList(l);
        setSelected((cur) => (cur && l.runs.some((r) => r.run === cur) ? cur : defaultRun(l.runs)));
      })
      .catch((e: unknown) => {
        if (!live) return;
        const a = e instanceof ApiError ? e : new ApiError(0, 'ERROR', String(e));
        setError({ status: a.status, code: a.code, message: a.message });
      });
    return () => {
      live = false;
    };
  }, [reload]);

  useEffect(() => {
    if (!selected) return;
    let live = true;
    setDetail(null);
    setDetailError(null);
    api
      .resultRun(EXPERIMENT, selected)
      .then((d) => live && setDetail(d))
      .catch((e: unknown) => live && setDetailError(e instanceof Error ? e.message : String(e)));
    return () => {
      live = false;
    };
  }, [selected]);

  const view = resultsView(list, error);
  const caption = detail ? runLabelText(detail.experiment, detail.label) : '';

  return (
    <>
      <header className="screen-head results-head">
        <div>
          <h1>Results</h1>
          <p className="muted">
            Measured runs that <span className="mono">fl_bench</span> wrote under <span className="mono">results/pilot/</span>. Only pilot runs
            exist so far; experiments E1 to E6 have not been run, so nothing here is a final result.
          </p>
        </div>
        <div className="head-actions">
          <button className="btn" onClick={() => setReload((n) => n + 1)} aria-label="Reload the list of measured runs">
            <RefreshCw aria-hidden="true" /> Reload
          </button>
        </div>
      </header>

      {view.kind === 'loading' && (
        <div className="card" aria-busy="true" aria-label="Loading measured runs">
          <div className="skeleton" style={{ height: 18, width: '30%' }} />
          <div className="skeleton" style={{ height: 120, marginTop: 16 }} />
        </div>
      )}
      {view.kind === 'error' && (
        <div className="banner red" role="alert">
          <AlertTriangle aria-hidden="true" />
          <span>
            <b>Cannot read the results.</b> {view.message}
          </span>
        </div>
      )}
      {view.kind === 'empty' && (
        <section className="card">
          <div className="empty results-empty">
            <BarChart3 aria-hidden="true" />
            <h3>No measured runs yet</h3>
            <p>
              The Results screen shows only runs that <span className="mono">fl_bench</span> wrote; it never draws sample data. Make a pilot
              run, then press Reload:
            </p>
            <pre className="mono">scripts/pilot.sh</pre>
            <p className="faint">Bridge answer: {view.message}</p>
          </div>
        </section>
      )}

      {view.kind === 'ready' && (
        <>
          <section className="card" aria-labelledby="runs-title">
            <div className="section-head">
              <h2 id="runs-title">Measured runs</h2>
              <span className="chip">{view.runs.length}</span>
              <span className="faint">Choose a run to draw its figures.</span>
            </div>
            <div className="table-wrap">
              <table className="versions runs-table">
                <thead>
                  <tr>
                    <th scope="col">Run</th>
                    <th scope="col">Subjects</th>
                    <th scope="col">Config</th>
                    <th scope="col">Seed</th>
                    <th scope="col">Commit</th>
                    <th scope="col">Erasures completed</th>
                    <th scope="col">Operations</th>
                    <th scope="col">Replay</th>
                    <th scope="col">Valid</th>
                    <th scope="col">Written (UTC)</th>
                  </tr>
                </thead>
                <tbody>
                  {view.runs.map((r) => {
                    const s = r.summary as Record<string, number | boolean | undefined>;
                    const l = r.label;
                    const on = r.run === selected;
                    return (
                      <tr key={r.run} className={on ? 'hit' : undefined} aria-selected={on}>
                        <td>
                          <button className="link-btn mono" onClick={() => setSelected(r.run)} aria-pressed={on}>
                            {r.run}
                          </button>
                        </td>
                        <td className="mono">{l?.subjects == null ? '—' : fmtInt(l.subjects)}</td>
                        <td className="mono">{l?.config ?? '—'}</td>
                        <td className="mono">{l?.seed ?? '—'}</td>
                        <td className="mono nowrap" title={l?.commit ?? ''}>
                          {l?.commit?.slice(0, 7) ?? '—'}
                          {l?.dirty ? <span className="faint"> +dirty</span> : null}
                        </td>
                        <td className="mono">
                          {String(s.completed ?? '—')} / {String(s.requests ?? '—')}
                        </td>
                        <td className="mono">{typeof s.operations === 'number' ? fmtInt(s.operations) : '—'}</td>
                        <td className="mono">{typeof s.replay_s === 'number' ? `${s.replay_s.toFixed(1)} s` : '—'}</td>
                        <td>{s.valid === true ? <span className="chip teal">valid</span> : <span className="chip red">invalid</span>}</td>
                        <td className="mono nowrap faint">{r.written_at ? r.written_at.replace('T', ' ').replace('Z', '') : '—'}</td>
                      </tr>
                    );
                  })}
                </tbody>
              </table>
            </div>
          </section>

          {detailError && (
            <div className="banner red" role="alert">
              <AlertTriangle aria-hidden="true" />
              <span>
                <b>Cannot read run {selected}.</b> {detailError}
              </span>
            </div>
          )}
          {!detail && !detailError && (
            <div className="results-grid" aria-busy="true" aria-label="Loading the run">
              {[0, 1, 2, 3].map((i) => (
                <div className="card" key={i}>
                  <div className="skeleton" style={{ height: 180 }} />
                </div>
              ))}
            </div>
          )}
          {detail && (
            <div className="results-grid" key={detail.run}>
              <div className="banner gray run-banner wide">
                <FlaskConical aria-hidden="true" />
                <span>
                  <b className="mono">{caption}</b>
                  <br />
                  {fmtInt(detail.summary.completed)} of {fmtInt(detail.summary.requests)} erasures completed
                  {detail.summary.censored ? `, ${detail.summary.censored} censored` : ''} · {fmtInt(detail.summary.operations)} operations ·
                  replay {detail.summary.replay_s.toFixed(1)} s · audit log {detail.summary.verify_log} · {String(detail.environment.cpu_model)},{' '}
                  {String(detail.environment.threads)} threads. One run: no spread, no confidence interval.
                </span>
              </div>
              <Figure
                id="fig-timeline"
                wide
                title="Erasure timeline"
                caption={caption}
                note={
                  <>
                    One row per erasure request, ordered by request time. Steps shorter than 3 px are drawn 3 px wide, each after the one before, so all five stay visible; the
                    tooltip has the exact durations (hover, or focus the chart and use ↑ ↓).
                  </>
                }
              >
                <Legend items={STEPS.filter((s) => detail.label.encrypt || s.key !== 'key').map((s) => ({ label: s.label, color: SEG_VAR[s.key] }))} />
                <ErasureTimeline d={detail} />
              </Figure>
              <Figure
                id="fig-steps"
                title="Step durations"
                caption={caption}
                note="Solid bar: median. Light bar: 95th percentile. Tick: maximum. Log scale; nearest-rank percentiles over the requests that finished each step."
              >
                <StepDurations d={detail} />
              </Figure>
              <Figure
                id="fig-latency"
                title="Latency by operation"
                caption={caption}
                note="Measured phase only, nearest-rank percentiles, log scale (the same numbers as the PostgreSQL catalogue's metric table)."
              >
                <LatencyChart d={detail} />
              </Figure>
              <Figure
                id="fig-write"
                title="Write amplification"
                caption={caption}
                note="(WAL + flush + compaction bytes written) / logical bytes, as in the catalogue. Logical bytes: each successful insert or correction's key and plaintext payload."
              >
                <WriteChart d={detail} />
              </Figure>
              <Figure id="fig-lsm" title="LSM shape at the end of the run" caption={caption}>
                <LsmChart d={detail} />
              </Figure>
            </div>
          )}
        </>
      )}
    </>
  );
}
