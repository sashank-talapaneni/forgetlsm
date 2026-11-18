const { useState, useEffect, useRef, useCallback, useMemo } = React;

/* ---------- time helpers ---------- */
const toDay = (s) => Math.round(Date.parse(s + 'T00:00:00Z') / 86400000);
const fromDay = (d) => new Date(Math.floor(d) * 86400000).toISOString().slice(0, 10);
const OPEN = 1e9;
const frac = (h, m) => (h * 60 + m) / 1440;
const D = (s, h = 0, m = 0) => toDay(s) + frac(h, m);
const X0 = toDay('2027-01-01'), X1 = X0 + 181, Y0 = toDay('2027-01-01'), Y1 = Y0 + 79;
const PX = [70, 650], PY = [30, 330];
const xS = (d) => PX[0] + (Math.min(Math.max(d, X0), X1) - X0) / (X1 - X0) * (PX[1] - PX[0]);
const yS = (t) => PY[1] - (Math.min(Math.max(t, Y0), Y1) - Y0) / (Y1 - Y0) * (PY[1] - PY[0]);

const RECORDS = {
  CGPA: { label: 'CGPA', versions: [
    { id: 'v1', vf: D('2027-01-01'), vt: OPEN, tf: D('2027-01-01'), tt: D('2027-03-10'), val: '9.2' },
    { id: 'v2', vf: D('2027-01-01'), vt: D('2027-03-01'), tf: D('2027-03-10'), tt: OPEN, val: '9.2' },
    { id: 'v3', vf: D('2027-03-01'), vt: OPEN, tf: D('2027-03-10'), tt: OPEN, val: '9.5' } ] },
  NOTE: { label: 'Advisory note', versions: [
    { id: 'v1', vf: D('2027-01-01'), vt: OPEN, tf: D('2027-01-01'), tt: OPEN, val: 'Meet advisor before May' } ] },
};
const versionsFor = (rec, stage) => {
  const base = RECORDS[rec].versions;
  if (rec === 'NOTE') return stage >= 1 ? base : [];
  if (stage >= 2) return base;
  if (stage === 1) return [{ ...base[0], tt: OPEN }];
  return [];
};
const queryRec = (vers, v, k) => vers.find((x) => x.vf <= v && v < x.vt && x.tf <= k + 0.9999 && k + 0.9999 < x.tt) || null;
const fmtT = (t) => t >= OPEN ? 'open' : fromDay(t).slice(5);
const fmtV = (d) => d >= OPEN ? 'open' : fromDay(d).slice(5);

/* ---------- audit chain (real SHA-256) ---------- */
async function sha(s) {
  try {
    const b = await crypto.subtle.digest('SHA-256', new TextEncoder().encode(s));
    return [...new Uint8Array(b)].map((x) => x.toString(16).padStart(2, '0')).join('');
  } catch (e) {
    let h = 2166136261; for (const c of s) { h ^= c.charCodeAt(0); h = Math.imul(h, 16777619); }
    return (h >>> 0).toString(16).padStart(8, '0').repeat(8);
  }
}
const GENESIS = '0'.repeat(64);
const entryText = (prev, e) => [prev, e.seq, e.time, e.event, e.token].join('|');
async function makeEntry(prev, seq, time, event, token) {
  const e = { seq, time, event, token };
  e.hash = await sha(entryText(prev, e));
  return e;
}
async function seedAudit() { return []; }
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const reduced = () => window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches;

/* ---------- strata backdrop ---------- */
function Backdrop() {
  const shapes = useMemo(() => {
    let s = 7; const r = () => (s = (s * 16807) % 2147483647) / 2147483647;
    const bands = Array.from({ length: 18 }, (_, i) => ({ y: i * 56, h: 56, o: i % 2 ? 0.0 : 0.6 }));
    const rects = Array.from({ length: 34 }, () => {
      const y = Math.floor(r() * 16) * 56 + 8, h = 40 - Math.floor(r() * 12), x = r() * 1300, w = 120 + r() * 420;
      return { x, y, w, h, t: r() > 0.72 };
    });
    const hex = Array.from({ length: 70 }, () => ({ x: 900 + r() * 640, y: 40 + r() * 920, c: '0123456789abcdef'[Math.floor(r() * 16)], o: 0.12 + r() * 0.3 }));
    return { bands, rects, hex };
  }, []);
  return (
    <div className="backdrop" aria-hidden="true">
      <svg viewBox="0 0 1600 1000" preserveAspectRatio="xMidYMid slice">
        <defs><linearGradient id="fade" x1="0" y1="0" x2="1" y2="0"><stop offset="0" stopColor="#0a131b" stopOpacity="0.4" /><stop offset="1" stopColor="#0a131b" stopOpacity="0" /></linearGradient></defs>
        {shapes.bands.map((b, i) => <rect key={i} x="0" y={b.y} width="1600" height={b.h} fill="#12212d" opacity={b.o} />)}
        {shapes.bands.map((b, i) => <line key={'l' + i} x1="0" x2="1600" y1={b.y} y2={b.y} stroke="#2c4458" strokeOpacity="0.7" />)}
        {shapes.rects.map((q, i) => <rect key={i} x={q.x} y={q.y} width={q.w} height={q.h} rx="3" fill={q.t ? '#34c3b3' : 'none'} fillOpacity="0.09" stroke={q.t ? '#34c3b3' : '#6f8aa0'} strokeOpacity={q.t ? 0.5 : 0.36} />)}
        {shapes.hex.map((h, i) => <text key={i} x={h.x} y={h.y} fontSize="13" fontFamily="IBM Plex Mono, monospace" fill="#34c3b3" opacity={h.o}>{h.c}</text>)}
        <rect width="1600" height="1000" fill="url(#fade)" />
      </svg>
    </div>
  );
}

/* ---------- bitemporal plot with hex-dissolve erasure ---------- */
function Plot({ vers, q, erased, compact, erasedOn }) {
  const [mode, setMode] = useState(erased ? 'gone' : 'live');
  const prev = useRef(erased);
  const cv = useRef(null), wrap = useRef(null);
  const vb = compact ? [60, 20, 600, 300] : [0, 0, 700, 400];
  const geo = vers.map((v) => ({ id: v.id, x1: xS(v.vf), x2: xS(Math.min(v.vt, X1)), y1: yS(Math.min(v.tt, Y1)), y2: yS(v.tf) }));
  useEffect(() => {
    if (erased && !prev.current) {
      if (reduced()) setMode('gone'); else setMode('dissolve');
    } else if (!erased) setMode('live');
    else if (erased && mode === 'live' && prev.current) setMode('gone');
    prev.current = erased;
  }, [erased]);
  useEffect(() => {
    if (mode !== 'dissolve') return;
    const c = cv.current, w = wrap.current; if (!c || !w) return;
    const dpr = window.devicePixelRatio || 1, W = w.clientWidth, H = w.clientHeight;
    c.width = W * dpr; c.height = H * dpr;
    const g = c.getContext('2d'); g.scale(dpr, dpr);
    const sc = W / vb[2];
    const cells = [];
    geo.forEach((r, ri) => {
      for (let x = r.x1; x < r.x2; x += 13) for (let y = r.y1; y < r.y2; y += 15) cells.push({ x, y, d: Math.random() * 1300, ri, ch: '0123456789abcdef'[Math.floor(Math.random() * 16)] });
    });
    const t0 = performance.now(); let raf;
    const tick = (t) => {
      const e = t - t0; g.clearRect(0, 0, W, H);
      g.font = `${Math.max(9, 11 * sc)}px "IBM Plex Mono", monospace`; g.textBaseline = 'top';
      let alive = false;
      for (const c of cells) {
        const a = 1 - Math.min(Math.max((e - c.d) / 750, 0), 1);
        if (a <= 0) continue; alive = true;
        if (Math.random() < 0.18) c.ch = '0123456789abcdef'[Math.floor(Math.random() * 16)];
        g.fillStyle = (c.ri === 0 && vers.length > 1 ? 'rgba(147,165,179,' : 'rgba(52,195,179,') + (a * 0.9).toFixed(2) + ')';
        g.fillText(c.ch, (c.x - vb[0]) * sc, (c.y - vb[1]) * sc);
      }
      if (alive) raf = requestAnimationFrame(tick); else setMode('gone');
    };
    raf = requestAnimationFrame(tick);
    return () => cancelAnimationFrame(raf);
  }, [mode]);
  const active = q && queryRec(vers, q.v, q.k);
  const showShapes = mode === 'live';
  return (
    <div className={'plotwrap' + (compact ? ' compact' : '')} ref={wrap}>
      {mode !== 'gone' && (
        <svg viewBox={vb.join(' ')} role="img" aria-label="Bitemporal plot: valid time horizontal, transaction time vertical, one rectangle per version">
          {!compact && <>
            {[['2027-02-01'], ['2027-03-01'], ['2027-04-01'], ['2027-05-01'], ['2027-06-01']].map(([d]) => <line key={d} className="gl" x1={xS(toDay(d))} x2={xS(toDay(d))} y1={PY[0]} y2={PY[1]} />)}
            {['2027-02-01', '2027-03-01'].map((d) => <line key={d} className="gl" y1={yS(toDay(d))} y2={yS(toDay(d))} x1={PX[0]} x2={PX[1]} />)}
            <line className="axis" x1={PX[0]} x2={PX[1]} y1={PY[1]} y2={PY[1]} /><line className="axis" x1={PX[0]} x2={PX[0]} y1={PY[0]} y2={PY[1]} />
          </>}
          <g style={{ opacity: showShapes ? 1 : 0, transition: 'opacity .5s' }}>
            {geo.map((r, i) => {
              const on = active && active.id === r.id;
              return <g key={r.id}>
                <rect x={r.x1} y={r.y1} width={r.x2 - r.x1} height={r.y2 - r.y1} rx="2" fill={on ? 'rgba(52,195,179,.22)' : 'rgba(147,165,179,.10)'} stroke={on ? '#34c3b3' : '#6f8394'} strokeWidth={on ? 2.5 : 1.2} />
                {(r.y2 - r.y1) > 24 && <text className="vt" x={r.x1 + 11} y={r.y1 + 20}>{`${r.id} · ${vers[i].val}`}</text>}
              </g>;
            })}
          </g>
          {!compact && q && showShapes && <>
            <line x1={xS(q.v)} x2={xS(q.v)} y1="24" y2={PY[1]} stroke="#e8eff4" strokeDasharray="5 4" strokeOpacity=".8" />
            <line x1="64" x2={PX[1]} y1={yS(q.k + 0.9999)} y2={yS(q.k + 0.9999)} stroke="#e8eff4" strokeDasharray="5 4" strokeOpacity=".8" />
            <circle cx={xS(q.v)} cy={yS(q.k + 0.9999)} r="6" fill={active ? '#34c3b3' : '#f0685d'} stroke="#0a131b" strokeWidth="2" />
          </>}
          {!compact && <>
            <g className="ax" textAnchor="middle">
              {['2027-01-01', '2027-02-01', '2027-03-01', '2027-04-01', '2027-05-01', '2027-06-01'].map((d) => <text key={d} x={xS(toDay(d))} y="350">{fromDay(toDay(d)).slice(5)}</text>)}
              <text x={PX[1]} y="350">open →</text>
            </g>
            <g className="ax" textAnchor="end">{['2027-01-01', '2027-02-01', '2027-03-01'].map((d) => <text key={d} x="62" y={yS(toDay(d)) + 4}>{fromDay(toDay(d)).slice(5)}</text>)}<text x="62" y="34">03-20</text></g>
            <text className="axl" x="360" y="382" textAnchor="middle">valid time (when it was true)</text>
            <text className="axl" x="16" y="180" textAnchor="middle" transform="rotate(-90 16 180)">transaction time (when we knew)</text>
          </>}
        </svg>
      )}
      {mode === 'dissolve' && <canvas ref={cv} aria-hidden="true" />}
      {mode === 'gone' && (
        <div className="tomb" role="status">
          <b>Subject erased</b>
          <span>{erasedOn ? `Erased on ${erasedOn}, request 1.` : 'Erasure in progress.'}</span>
          <span className="muted">No values and no versions remain. A tombstone keeps reads answering ERASED.</span>
        </div>
      )}
    </div>
  );
}

/* ---------- charts ---------- */
const CFG = { A: 'var(--muted)', B: 'var(--blue)', C: 'var(--amber)', D: 'var(--teal)' };
function LineChart({ series, xDomain, xTicks, yMax, yTicks, xLabel, yLabel, cat }) {
  const W = 560, H = 250, L = 56, R = 540, T = 24, B = 190;
  const px = (x) => cat ? L + (x / (cat - 1)) * (R - L) : L + ((x - xDomain[0]) / (xDomain[1] - xDomain[0])) * (R - L);
  const py = (y) => B - (y / yMax) * (B - T);
  return (
    <svg viewBox={`0 0 ${W} ${H}`} width="100%" role="img" aria-label={`${yLabel} against ${xLabel}`} style={{ display: 'block' }}>
      {yTicks.map((t) => <g key={t}><line className="gl" x1={L} x2={R} y1={py(t)} y2={py(t)} /><text className="ax" x={L - 6} y={py(t) + 4} textAnchor="end">{t}</text></g>)}
      <line className="axis" x1={L} x2={R} y1={B} y2={B} /><line className="axis" x1={L} x2={L} y1={T} y2={B} />
      {xTicks.map((t, i) => <text key={i} className="ax" x={px(cat ? i : t.v)} y={B + 16} textAnchor="middle">{cat ? t : t.l}</text>)}
      {series.map((s) => <polyline key={s.k} points={s.pts.map(([x, y]) => `${px(x).toFixed(1)},${py(y).toFixed(1)}`).join(' ')} fill="none" strokeWidth="2.4" strokeLinejoin="round" strokeDasharray={s.k === 'A' ? '6 4' : undefined} style={{ stroke: CFG[s.k] }} />)}
      <text className="axl" x={(L + R) / 2} y="236" textAnchor="middle">{xLabel}</text>
      <text className="axl" x="12" y="108" textAnchor="middle" transform="rotate(-90 12 108)">{yLabel}</text>
    </svg>
  );
}
function BarChart({ cfgs, idx }) {
  const metrics = idx ? ['Write amp.', 'Space amp.'] : ['Read', 'Write', 'Historical'];
  const data = idx ? { A: [1, 1], B: [1.22, 1.08], C: [1.45, 1.19], D: [1.52, 1.25] } : { A: [1, 1, 1], B: [1.14, 1.22, 1.1], C: [1.31, 1.45, 1.2], D: [1.36, 1.52, 1.27] };
  const L = 56, R = 540, T = 24, B = 190, py = (y) => B - (y / 1.8) * (B - T);
  const gw = (R - L) / metrics.length, bw = Math.min(26, (gw - 30) / Math.max(cfgs.length, 1));
  return (
    <svg viewBox="0 0 560 250" width="100%" role="img" aria-label="Overhead against configuration A" style={{ display: 'block' }}>
      {[0, 0.6, 1.2, 1.8].map((t) => <g key={t}><line className="gl" x1={L} x2={R} y1={py(t)} y2={py(t)} /><text className="ax" x={L - 6} y={py(t) + 4} textAnchor="end">{t}×</text></g>)}
      <line className="axis" x1={L} x2={R} y1={B} y2={B} />
      {metrics.map((m, mi) => <g key={m}>
        {cfgs.map((c, ci) => { const x = L + mi * gw + (gw - cfgs.length * bw) / 2 + ci * bw; const v = data[c][mi]; return <rect key={c} x={x} y={py(v)} width={bw - 3} height={B - py(v)} rx="2" style={{ fill: CFG[c] }} />; })}
        <text className="ax" x={L + mi * gw + gw / 2} y={B + 16} textAnchor="middle">{m}</text></g>)}
      <text className="axl" x="12" y="108" textAnchor="middle" transform="rotate(-90 12 108)">cost against A</text>
    </svg>
  );
}
const mk = (xs, base, slope, curve = 1) => xs.map((x, i) => [i, base * (1 + slope * Math.pow(i, curve))]);
const EXPS = {
  E1: { name: 'E1 · cost of mechanisms', figs: ['F1 · Read, write and historical-query latency', 'F5 · Write and space amplification'] },
  E2: { name: 'E2 · erasure fraction', figs: ['F2 · Managed-file latency at 5% erased', 'F3 · Managed-file latency against erasure fraction'] },
  E3: { name: 'E3 · deadline and budget', figs: ['F4 · Managed-file latency against budget B'] },
  E4: { name: 'E4 · data size', figs: ['F8 · Read p95 against subject count'] },
  E5: { name: 'E5 · burst against foreground', figs: ['F6 · Foreground p95 around the burst'] },
  E6: { name: 'E6 · history and tombstones', figs: ['F7 · Historical-query latency against versions per record'] },
};
function Figure({ exp, idx, cfgs }) {
  const sel = (arr) => arr.filter((s) => cfgs.includes(s.k));
  if (exp === 'E1') return <BarChart cfgs={cfgs} idx={idx} />;
  if (exp === 'E2' && idx === 0) {
    const cv = { C: [0, 6, 12, 20, 30, 40], D: [0, 4, 8, 14, 22, 30] }, ys = [0, 0, .4, .85, .98, 1];
    const s = sel(Object.keys(cv).map((k) => ({ k, pts: cv[k].map((x, i) => [x, ys[i]]) })));
    return <LineChart series={s} xDomain={[0, 40]} xTicks={[0, 10, 20, 30, 40].map((v) => ({ v, l: v }))} yMax={1} yTicks={[0, .5, 1]} xLabel="managed-file latency (s)" yLabel="fraction of requests done" />;
  }
  if (exp === 'E2') {
    const f = [0.1, 1, 5, 10], v = { C: [8, 12, 30, 52], D: [6, 9, 22, 38] };
    return <LineChart cat={4} series={sel(Object.keys(v).map((k) => ({ k, pts: v[k].map((y, i) => [i, y]) })))} xTicks={f.map((x) => x + '%')} yMax={60} yTicks={[0, 30, 60]} xLabel="fraction of subjects erased" yLabel="managed-file latency (s)" />;
  }
  const defs = {
    E3: [['budget B (concurrent jobs)', [1, 2, 4], 'managed-file latency (s)', 60, [0, 30, 60], { C: [48, 30, 19], D: [40, 24, 15] }]],
    E4: [['subjects', ['1,000', '10,000', '100,000'], 'p95 read (ms)', 12, [0, 6, 12], { A: [1.8, 2.2, 3], B: [2.1, 2.8, 3.9], C: [2.5, 3.5, 5.4], D: [2.7, 3.9, 6] }]],
    E5: [['seconds from burst start', ['-2', '-1', '0', '1', '2', '3'], 'foreground p95 (ms)', 24, [0, 12, 24], { A: [2.3, 2.3, 2.4, 2.4, 2.5, 2.4], B: [2.9, 3, 3.4, 4, 3.3, 3], C: [3.4, 3.6, 9, 18, 8, 4.2], D: [3.1, 3.3, 6.9, 12.5, 6.1, 3.6] }]],
    E6: [['versions per record', ['1', '4', '16'], 'historical-query p95 (ms)', 12, [0, 6, 12], { A: [2, 2.6, 3.6], B: [2.4, 3.1, 4.4], C: [2.8, 3.8, 6.1], D: [3, 4.2, 7] }]],
  };
  const d = defs[exp][idx]; if (!d) return null;
  return <LineChart cat={d[1].length} series={sel(Object.keys(d[5]).map((k) => ({ k, pts: d[5][k].map((y, i) => [i, y]) })))} xTicks={d[1].map(String)} yMax={d[3]} yTicks={d[4]} xLabel={d[0]} yLabel={d[2]} />;
}

/* ---------- small pieces ---------- */
const Chip = ({ kind = 'plain', children }) => <span className={'chip ' + kind}>{children}</span>;
const Key = ({ gone }) => (
  <svg className={'keyicon' + (gone ? ' gone' : '')} width="22" height="22" viewBox="0 0 24 24" fill="none" stroke={gone ? 'var(--red)' : 'var(--amber)'} strokeWidth="2" strokeLinecap="round" aria-hidden="true"><circle cx="8" cy="12" r="4" /><path d="M12 12h9M18 12v4M15 12v3" /></svg>
);
const shortH = (h) => h.slice(0, 8) + '…' + h.slice(-4);

function ChainStrip({ audit, chain, vstate }) {
  const label = { idle: 'Not verified yet', verifying: 'Verifying…', ok: `Chain intact · ${audit.length} entries`, bad: 'Chain broken' }[vstate];
  const kind = { idle: 'plain', verifying: 'amber', ok: 'teal', bad: 'red' }[vstate];
  return (
    <div className="card">
      <div className="row" style={{ justifyContent: 'space-between', alignItems: 'center', marginBottom: 6 }}>
        <h3 style={{ margin: 0 }}>Audit chain</h3><Chip kind={kind}>{label}</Chip>
      </div>
      <div className="chain" role="img" aria-label={`Audit chain of ${audit.length} entries, ${label}`}>
        {audit.map((e, i) => <React.Fragment key={e.seq}>{i > 0 && <span className={'lnk ' + (chain[i] || '')} />}<span className={'blk ' + (chain[i] || '')} title={e.event}>{e.seq}</span></React.Fragment>)}
      </div>
    </div>
  );
}

/* ---------- screens ---------- */
function Timeline({ s }) {
  const { v, k } = s.qd, setV = (x) => s.setQd((o) => ({ ...o, v: x })), setK = (x) => s.setQd((o) => ({ ...o, k: x }));
  const rec = s.rec, erased = s.er.step >= 3, gone = s.er.step >= 5;
  const q = { v: toDay(v), k: toDay(k) };
  const vers = versionsFor(rec, s.stage);
  const ans = erased ? null : queryRec(vers, q.v, q.k);
  return <>
    <Head title="Record timeline" sub="One rectangle per version of a record. Pick a valid date and a knowledge date to see which version answers." />
    <div className="row">
      <div className="field"><label htmlFor="dv">Valid date (v)</label><input id="dv" className="ctl mono" style={{ width: 160 }} type="date" min="2027-01-01" max="2027-06-30" value={v} onChange={(e) => e.target.value && setV(e.target.value)} /></div>
      <div className="field"><label htmlFor="dk">Knowledge date (k)</label><input id="dk" className="ctl mono" style={{ width: 160 }} type="date" min="2027-01-01" max="2027-03-20" value={k} onChange={(e) => e.target.value && setK(e.target.value)} /></div>
      {gone ? <div className="answer red" role="status"><b className="big">NOT_FOUND</b><small>The external ID no longer resolves. Token status: ERASED, request 1, erased {s.er.reqAt}.</small></div>
        : erased ? <div className="answer red" role="status"><b className="big">ERASED</b><small>Access was blocked. No value is returned while the key and index entries are removed.</small></div>
        : ans ? <div className="answer" role="status"><b className="big">{RECORDS[rec].label} = {ans.val}</b><small>From version {ans.id}, valid from {fmtV(ans.vf)}, recorded {fmtT(ans.tf)}</small></div>
        : <div className="answer gray" role="status"><b className="big">No version</b><small>Nothing was known for valid date {v} on {k}. Try a later knowledge date.</small></div>}
    </div>
    <div className="grid2" style={{ gridTemplateColumns: 'repeat(auto-fit,minmax(min(100%,420px),1fr))' }}>
      <div className="card"><Plot vers={vers} q={q} erased={s.er.step >= 4} erasedOn={s.er.doneAt || s.er.reqAt} /></div>
      <div className="card tblwrap"><h3>Versions of {RECORDS[rec].label} · S000001</h3>
        {erased ? <p className="muted" style={{ margin: 0 }}>The version list is hidden once access is blocked.</p> :
          <table className="tbl"><thead><tr><th>Ver</th><th>Valid (2027)</th><th>Known (2027)</th><th>Value</th></tr></thead><tbody>
            {vers.map((x) => <tr key={x.id} className={ans && ans.id === x.id ? 'hl' : ''}><td><b>{x.id}</b></td><td className="mono">{fmtV(x.vf)} → {fmtV(x.vt)}</td><td className="mono">{fmtT(x.tf)} → {fmtT(x.tt)}</td><td><b>{x.val}</b></td></tr>)}
          </tbody></table>}
        <p className="muted" style={{ fontSize: 13, margin: '12px 0 0' }}>Read-only screen. Records are created and corrected from the CLI (<span className="mono">forgetlsm put</span>, <span className="mono">forgetlsm correct</span>).</p>
      </div>
    </div>
  </>;
}

function Erasure({ s }) {
  const { er, request, cancel, verify, tamper, audit, chain, vstate } = s;
  const running = er.phase === 'running' || er.phase === 'completed';
  const state = { idle: 'NONE', postponed: 'POSTPONED', running: er.step < 5 ? ['REQUESTED', 'AUTHORIZED', 'ACCESS_BLOCKED', 'KEY_REMOVED', 'CLEANUP_PENDING'][Math.max(er.step - 1, 0)] : 'CLEANUP_PENDING', completed: 'COMPLETED' }[er.phase];
  const stepName = ['Request', 'Authorize', 'Block access', 'Remove key', 'Tombstone', 'Cleanup', 'File check'];
  const stSub = (i) => {
    const st = i + 1;
    if (st <= er.step) return (er.times[i] || er.reqAt || '').slice(5);
    if (er.phase === 'running' && st === er.step + 1) return st === 6 ? `${er.cleanup} of 5 items` : st === 7 ? 'scanning files' : 'working';
    return 'waiting';
  };
  const cls = (i) => (i + 1 <= er.step ? 'done' : er.phase === 'running' && i + 1 === er.step + 1 ? 'now' : '');
  const kg = er.step >= 4;
  return <>
    <Head title="Erasure panel" sub="Request an erasure and follow it through the seven steps. The panel shows what the engine reports and never edits records." />
    <div className="card row">
      <div className="field"><label htmlFor="eid">Subject external ID</label><input id="eid" className="ctl mono" style={{ width: 200 }} value="S000001" readOnly /></div>
      <button className="btn primary" onClick={request} disabled={er.phase !== 'idle'}>Request erasure</button>
      <button className="btn" onClick={cancel} disabled={er.phase !== 'postponed'}>Cancel request</button>
      <div style={{ flex: '1 1 220px', textAlign: 'right' }} className="muted">{er.phase === 'idle' ? 'No open request' : <>Open request 1 · attempt 1 · deadline <span className="mono">{er.deadline}</span></>}</div>
    </div>
    <div className="grid2" style={{ gridTemplateColumns: 'repeat(auto-fit,minmax(min(100%,340px),1fr))' }}>
      <div className="card"><div className="row" style={{ justifyContent: 'space-between', alignItems: 'center', marginBottom: 8 }}><h3 style={{ margin: 0 }}>Records of S000001</h3>
        <span className="keychip"><Key gone={kg} /><Chip kind={kg ? 'red' : 'amber'}>{kg ? 'key removed' : 'key present'}</Chip></span></div>
        <Plot vers={versionsFor("CGPA", s.stage)} q={null} erased={er.step >= 4} compact erasedOn={er.reqAt} /></div>
      <div className={'card'} style={er.phase === 'postponed' ? { borderColor: 'var(--amber)', background: 'var(--amberbg)' } : {}}>
        <div className="row" style={{ alignItems: 'center', gap: 10 }}><h3 style={{ margin: 0 }}>Request status</h3><Chip kind={er.phase === 'completed' ? 'teal' : er.phase === 'postponed' ? 'amber' : er.phase === 'idle' ? 'plain' : 'teal'}>{state}</Chip></div>
        {er.phase === 'idle' && <p className="muted" style={{ marginTop: 8 }}>Request an erasure to start. With the clock before 2027-06-30 the request will be postponed because the retention period is still running.</p>}
        {er.phase === 'postponed' && <>
          {er.reasons.map((r) => <div key={r.code} className="reason"><b>{r.code}</b> · <span className="muted">{r.detail}</span></div>)}
          <p style={{ margin: '10px 0 0', color: 'var(--muted)', fontSize: 13 }}>Keys and reads stay unchanged while postponed. {er.reasons.some((r) => r.code === 'RETENTION_ACTIVE') && !er.reasons.some((r) => r.code === 'HOLD_ACTIVE') ? 'Next check on 2027-06-30.' : 'Re-checked when the hold is released.'} In the prototype, use the controls in the sidebar.</p></>}
        {running && <p className="muted" style={{ marginTop: 8 }}>{er.phase === 'completed' ? `Erasure completed. Managed files hold no trace of the subject. Took ${er.secs} s in this prototype.` : 'Access is blocked first, then the key is removed, then cleanup rewrites managed files until a file check finds nothing.'}</p>}
      </div>
    </div>
    <div className="card" id="progress" aria-live="polite"><h3>Progress</h3>
      <div className="steps">{stepName.map((n, i) => <div key={n} className={'step ' + cls(i)}><div className="t"><span className="dot">{i + 1 <= er.step ? '✓' : i + 1}</span>{n}</div><span className="mono muted">{stSub(i)}</span></div>)}</div>
      <div className="row" style={{ marginTop: 12, alignItems: 'center', gap: 12, flexWrap: 'nowrap' }}><div className="bar" style={{ flex: 1 }}><i style={{ width: (er.step >= 6 ? 100 : er.cleanup / 5 * 100) + '%' }} /></div><span className="muted" style={{ fontSize: 12, whiteSpace: 'nowrap' }}>cleanup {Math.min(er.cleanup, 5)} of 5 · budget B: 1 job at a time</span></div>
    </div>
    <div className="grid2" style={{ gridTemplateColumns: 'repeat(auto-fit,minmax(min(100%,340px),1fr))' }}>
      <div className="card" id="filecheck"><h3>Managed-file check</h3><div className="tblwrap"><table className="tbl"><thead><tr><th>Scan</th><th>Before cleanup</th><th>After cleanup</th></tr></thead><tbody>
        <tr><td>SST files, token hits</td><td className="mono">{er.step >= 4 || er.phase === 'completed' ? 7 : '—'}</td><td className="mono">{er.step >= 7 ? 0 : er.step >= 4 ? 'pending' : '—'}</td></tr>
        <tr><td>WAL, token hits</td><td className="mono">{er.step >= 4 || er.phase === 'completed' ? 3 : '—'}</td><td className="mono">{er.step >= 7 ? 0 : er.step >= 4 ? 'pending' : '—'}</td></tr></tbody></table></div>
        <p style={{ margin: '12px 0 0', fontSize: 13 }}>Access removal: <b className="mono">{er.step >= 3 ? '1.8 ms' : '—'}</b> · File erasure: <b className="mono">{er.step >= 7 ? er.secs + ' s' : '—'}</b></p></div>
      <div className="card" id="audit"><div className="row" style={{ alignItems: 'center', marginBottom: 8, gap: 10 }}><h3 style={{ margin: 0 }}>Audit log</h3>
        <button className="btn sm" onClick={verify} disabled={vstate === 'verifying'}>Verify log</button>
        <button className="btn sm" onClick={tamper} title="Prototype only: changes one byte of entry 3">Flip a byte</button>
        {vstate === 'ok' && <Chip kind="teal">OK</Chip>}{vstate === 'bad' && <Chip kind="red">HASH_MISMATCH at seq {s.badSeq}</Chip>}</div>
        <div className="tblwrap" style={{ maxHeight: 250, overflowY: 'auto' }}><table className="tbl"><thead><tr><th>Seq</th><th>Time</th><th>Event</th><th>Hash</th></tr></thead><tbody>
          {audit.slice(-8).map((e) => <tr key={e.seq}><td className="mono">{e.seq}</td><td className="mono">{e.time.slice(5, 10)}</td><td style={{ fontWeight: 500 }}>{e.event}</td><td className="mono muted">{shortH(e.hash)}</td></tr>)}</tbody></table></div></div>
    </div>
    <ChainStrip audit={audit} chain={chain} vstate={vstate} />
  </>;
}

function Results() {
  const [exp, setExp] = useState('E2'); const [cfgs, setCfgs] = useState(['A', 'B', 'C', 'D']);
  const e = EXPS[exp];
  const tog = (c) => setCfgs((x) => x.includes(c) ? (x.length > 1 ? x.filter((y) => y !== c) : x) : [...x, c].sort());
  return <>
    <Head title="Results" sub="Figures and tables from the benchmark runs, read from the results folder and the PostgreSQL catalogue." extra={<Chip kind="amber">Sample data, not measured</Chip>} />
    <div className="row">
      <div className="field"><label htmlFor="exp">Experiment</label><select id="exp" className="ctl" style={{ width: 280 }} value={exp} onChange={(x) => setExp(x.target.value)}>{Object.entries(EXPS).map(([k, v]) => <option key={k} value={k}>{v.name}</option>)}</select></div>
      <div className="field"><span className="lbl">Configurations</span><div className="legend" style={{ height: 36 }}>{['A', 'B', 'C', 'D'].map((c) => <label key={c} className="cfg"><input type="checkbox" checked={cfgs.includes(c)} onChange={() => tog(c)} /><span className="sw" style={{ background: CFG[c], marginRight: 0 }} />{c}</label>)}</div></div>
      <div style={{ flex: '1 1 200px', textAlign: 'right' }} className="muted">Run <span className="mono">{exp.toLowerCase()}-run3</span> · 3 runs · median and min–max</div>
    </div>
    <div className="grid2">{e.figs.map((f, i) => <div className="card" key={f}><h3>{f}</h3><Figure exp={exp} idx={i} cfgs={cfgs} /></div>)}</div>
    <div className="grid2">
      <div className="card tblwrap"><h3>Erasure latency</h3><table className="tbl"><thead><tr><th>Config</th><th>Access removal</th><th>File erasure</th></tr></thead><tbody>
        <tr><td>A</td><td className="mono">not supported</td><td className="mono">not supported</td></tr><tr><td>B</td><td className="mono">1.9 ms</td><td className="mono">not guaranteed</td></tr><tr><td>C</td><td className="mono">2.1 ms</td><td className="mono">42 s</td></tr><tr><td>D</td><td className="mono">1.8 ms</td><td className="mono">27 s</td></tr></tbody></table></div>
      <div className="card tblwrap"><h3>Overhead against config A</h3><table className="tbl"><thead><tr><th>Config</th><th>Read</th><th>Write</th><th>Space</th></tr></thead><tbody>
        <tr><td>A</td><td className="mono">1.00×</td><td className="mono">1.00×</td><td className="mono">1.00×</td></tr><tr><td>B</td><td className="mono">1.14×</td><td className="mono">1.22×</td><td className="mono">1.08×</td></tr><tr><td>C</td><td className="mono">1.31×</td><td className="mono">1.45×</td><td className="mono">1.19×</td></tr><tr><td>D</td><td className="mono">1.36×</td><td className="mono">1.52×</td><td className="mono">1.25×</td></tr></tbody></table></div>
    </div>
    <p className="muted" style={{ fontSize: 12, margin: 0 }}>Curves and numbers here are invented to show the layout. The real screen reads CSV files written by fl_bench.</p>
  </>;
}

function Spec() {
  const T = ({ h, rows }) => <div className="card tblwrap"><table className="tbl"><thead><tr>{h.map((x) => <th key={x}>{x}</th>)}</tr></thead><tbody>{rows.map((r, i) => <tr key={i}>{r.map((c, j) => <td key={j} className={j === 0 ? 'mono' : ''}>{c}</td>)}</tr>)}</tbody></table></div>;
  return <div className="spec" style={{ display: 'flex', flexDirection: 'column', gap: 20 }}>
    <Head title="UI build spec" sub="What gets built for the UI phase. Everything on the other screens in this prototype is the visual target." />
    <div><h2>Stack</h2><T h={['Layer', 'Choice', 'Why']} rows={[
      ['Framework', 'React 18 + TypeScript + Vite', 'Fast dev loop, strong typing for the engine protocol'],
      ['Plot and charts', 'SVG written in React, d3-scale and d3-array for maths', 'The bitemporal plot is custom; no charting library fits'],
      ['Animation', 'Framer Motion for steps and panels, canvas for the hex dissolve', 'Respects prefers-reduced-motion'],
      ['Styling', 'CSS variables, no UI kit', 'Tokens in this prototype carry over unchanged'],
      ['Bridge', 'FastAPI (Python) spawning `forgetlsm serve`', 'Browsers cannot read stdin/stdout; keeps the engine untouched'],
      ['Tests', 'Vitest for logic, Playwright for the three screens', 'Screens checked against the live engine']]} /></div>
    <div><h2>Screens and routes</h2><T h={['Route', 'Screen', 'Reads', 'Writes']} rows={[
      ['#timeline', 'Record timeline', 'versions, query(v,k)', 'none'],
      ['#erasure', 'Erasure panel', 'request state, file check, audit log', 'request erasure, cancel, verify log'],
      ['#results', 'Results', 'results/*.csv, catalogue', 'none']]} /></div>
    <div><h2>Components</h2><T h={['Component', 'Used on', 'Notes']} rows={[
      ['AppShell, Sidebar, StatusChips', 'all', 'Config, engine connection, clock'],
      ['Strata backdrop', 'all', 'Decorative, aria-hidden, static'],
      ['BitemporalPlot', 'Timeline, Erasure', 'SVG rectangles, crosshair, hex dissolve canvas on erase'],
      ['DateField, AnswerCard, VersionTable', 'Timeline', 'Half-open interval logic lives in the engine, not the UI'],
      ['RequestForm, Stepper, ProgressBar', 'Erasure', 'Seven steps, step 6 shows cleanup items'],
      ['PostponementCard, FileCheckTable', 'Erasure', 'Reasons listed one per row'],
      ['AuditTable, ChainStrip, VerifyButton', 'Erasure, all', 'Blocks light up in order; a bad link breaks red'],
      ['PresenterBar', 'all', 'Ten steps, talking point, command to copy, arrow-key control'],
      ['ExperimentPicker, ConfigToggles, LineChart, BarChart, ResultTable', 'Results', 'Same card for F1 to F8']]} /></div>
    <div><h2>Bridge API</h2><T h={['Call', 'Engine command']} rows={[
      ['GET /api/state?subject=', 'status'], ['GET /api/query?subject=&record=&v=&k=', 'query'], ['POST /api/erasure', 'erase request'], ['DELETE /api/erasure/:id', 'erase cancel'],
      ['POST /api/verify', 'verify-log'], ['POST /api/demo/:n', 'runs demo step n against the real engine'], ['WS /api/events', 'state-change events from serve mode'], ['GET /api/results/:experiment', 'reads CSV files']]} /></div>
    <div><h2>Decisions to confirm</h2>
      <p>1. The UI is a presentation console. Presenter mode runs the ten demo steps with one click each and shows the matching CLI command. The CLI stays the real interface and the fallback if the UI fails on the day.</p>
      <p>2. Strata backdrop and hex dissolve are the one memorable visual. Everything else stays quiet.</p>
      <p>3. Results screen is cut first if time runs short. Presenter mode is not: it is how the project gets demonstrated.</p></div>
  </div>;
}

function Head({ title, sub, extra }) {
  return <div className="head"><div><h1>{title}</h1><p>{sub}</p></div><div className="chips"><Chip>Config D</Chip><Chip kind="teal">Engine connected (prototype)</Chip>{extra}</div></div>;
}


function PresenterBar({ demo, DEMO, busy, out, next, restart, end }) {
  const cur = demo >= 0 ? DEMO[demo] : null, last = demo === DEMO.length - 1;
  const [copied, setCopied] = useState(false);
  const copy = () => { try { navigator.clipboard.writeText(cur.cmd).then(() => { setCopied(true); setTimeout(() => setCopied(false), 1200); }, () => {}); } catch (e) {} };
  return (
    <div className="pbar" role="region" aria-label="Presenter">
      <div className="pdots" aria-hidden="true">{DEMO.map((d, i) => <i key={i} className={i < demo ? 'done' : i === demo ? 'cur' : ''} />)}</div>
      <div className="pbody">
        <div className="ptext">
          {cur ? <>
            <div className="ptitle"><span className="muted">Step {demo + 1} of {DEMO.length}</span> {cur.t}</div>
            <p>{cur.say}</p>
            <div className="pcmd"><code>{cur.cmd}</code><button className="btn sm" onClick={copy}>{copied ? 'Copied' : 'Copy command'}</button></div>
            {out && <pre className="pout">{out}</pre>}
          </> : <><div className="ptitle">Presenter mode</div><p>Ten steps from first insert to verified erasure. Press Start, then Next step, or use the right arrow key. Escape exits.</p></>}
        </div>
        <div className="pbtns">
          <button className="btn primary" onClick={next} disabled={busy || last}>{demo < 0 ? 'Start' : busy ? 'Working…' : last ? 'Done' : 'Next step'}</button>
          <button className="btn" onClick={restart}>Restart</button>
          <button className="btn" onClick={end}>Exit</button>
        </div>
      </div>
    </div>
  );
}

/* ---------- app ---------- */
const CLOCKS = ['2027-01-01', '2027-03-10', '2027-03-15', '2027-06-01', '2027-06-30', '2027-07-01'];
const INIT = { phase: 'idle', step: 0, cleanup: 0, reasons: [], times: [], reqAt: null, doneAt: null, deadline: null, secs: null };
function App() {
  const [route, setRoute] = useState((location.hash || '#timeline').slice(1));
  useEffect(() => { const f = () => setRoute((location.hash || '#timeline').slice(1)); addEventListener('hashchange', f); return () => removeEventListener('hashchange', f); }, []);
  const [clock, setClock] = useState('2027-03-15'), [hold, setHold] = useState(false), [rec, setRec] = useState('CGPA');
  const [er, setEr] = useState(INIT);
  const [stage, setStage] = useState(2), [qd, setQd] = useState({ v: '2027-03-05', k: '2027-03-11' }), [demo, setDemo] = useState(null), [busy, setBusy] = useState(false), [out, setOut] = useState('');
  const [audit, setAudit] = useState([]), auditRef = useRef([]);
  const [chain, setChain] = useState([]), [vstate, setVstate] = useState('idle'), [badSeq, setBadSeq] = useState(null);
  const run = useRef(0), clockRef = useRef(clock), tick = useRef(0);
  clockRef.current = clock;
  useEffect(() => { seedAudit().then((a) => { auditRef.current = a; setAudit(a); }); }, []);

  const addAudit = useCallback(async (event, token = 'S000001') => {
    const list = auditRef.current, prev = list.length ? list[list.length - 1].hash : GENESIS;
    tick.current += 1;
    const time = `${clockRef.current} 00:00:00.${String(tick.current).padStart(6, '0')}`;
    const e = await makeEntry(prev, list.length + 1, time, event, token);
    auditRef.current = [...list, e]; setAudit(auditRef.current); setVstate('idle'); setChain([]);
    return '+' + tick.current + 'µs';
  }, []);
  const reasonsFor = (c, h) => {
    const r = [];
    if (toDay(c) < toDay('2027-06-30')) r.push({ code: 'RETENTION_ACTIVE', detail: 'CGPA · retained until 2027-06-30' });
    if (toDay(c) < toDay('2027-03-31')) r.push({ code: 'RETENTION_ACTIVE', detail: 'Advisory note · retained until 2027-03-31' });
    if (h) r.push({ code: 'HOLD_ACTIVE', detail: 'hold h-1 · scope SUBJECT' });
    return r;
  };
  const begin = useCallback(async (skip) => {
    const id = ++run.current, ok = () => run.current === id, t0 = performance.now();
    const day = clockRef.current, dl = fromDay(toDay(day) + 7);
    setEr((s) => ({ ...s, phase: 'running', step: 0, cleanup: 0, reasons: [], times: [], reqAt: day, deadline: dl }));
    const seq = [['ERASURE_REQUESTED'], ['ERASURE_AUTHORIZED'], ['ACCESS_BLOCKED'], ['KEY_REMOVED'], ['TOMBSTONED', 'CLEANUP_QUEUED']];
    const times = [];
    for (let i = 0; i < seq.length; i++) {
      await sleep(i < skip ? 350 : 800); if (!ok()) return;
      let t = '+0µs'; if (i >= skip) { for (const ev of seq[i]) t = await addAudit(ev); } times.push(day + ' ' + t);
      setEr((s) => ({ ...s, step: i + 1, times: [...times] }));
    }
    await addAudit('CLEANUP_STARTED');
    for (let c = 1; c <= 5; c++) { await sleep(800); if (!ok()) return; setEr((s) => ({ ...s, cleanup: c })); }
    times.push(day + ' +0µs'); setEr((s) => ({ ...s, step: 6, times: [...times] }));
    await sleep(1100); if (!ok()) return;
    const t7 = await addAudit('CLEANUP_COMPLETED'); times.push(day + ' ' + t7);
    setEr((s) => ({ ...s, step: 7, phase: 'completed', times: [...times], doneAt: day, secs: ((performance.now() - t0) / 1000).toFixed(1) }));
  }, [addAudit]);
  const request = async () => {
    const r = reasonsFor(clock, hold);
    await addAudit('ERASURE_REQUESTED');
    if (!r.length) { begin(1); return; }
    await addAudit('ERASURE_POSTPONED');
    setEr({ ...INIT, phase: 'postponed', reasons: r, reqAt: clock, deadline: fromDay(toDay(clock) + 7) });
  };
  useEffect(() => {
    if (er.phase !== 'postponed') return;
    const r = reasonsFor(clock, hold);
    if (r.length === 0) { addAudit('ERASURE_AUTHORIZED').then(() => begin(2)); }
    else setEr((s) => ({ ...s, reasons: r }));
  }, [clock, hold]);
  const cancel = async () => { setEr(INIT); };
  const toggleHold = async (v) => { await addAudit(v ? 'HOLD_PLACED' : 'HOLD_RELEASED'); setHold(v); };
  const reset = () => { run.current++; setEr(INIT); setHold(false); setClock('2027-03-15'); tick.current = 0; seedAudit().then((a) => { auditRef.current = a; setAudit(a); setChain([]); setVstate('idle'); }); };
  const verify = async () => {
    setVstate('verifying'); setBadSeq(null);
    const list = auditRef.current; let prev = GENESIS; const st = [];
    for (let i = 0; i < list.length; i++) {
      const h = await sha(entryText(prev, list[i]));
      if (!reduced()) await sleep(Math.max(60, Math.min(160, 1400 / list.length)));
      if (h !== list[i].hash) { st[i] = 'bad'; setChain([...st]); setBadSeq(list[i].seq); setVstate('bad'); return; }
      st[i] = 'ok'; setChain([...st]); prev = list[i].hash;
    }
    setVstate('ok');
  };
  const tamper = () => {
    const l = [...auditRef.current]; if (l.length < 3) return;
    const e = { ...l[2] }; e.event = String.fromCharCode(e.event.charCodeAt(0) ^ 1) + e.event.slice(1); l[2] = e;
    auditRef.current = l; setAudit(l); setChain([]); setVstate('idle');
  };

  const erRef = useRef(er); erRef.current = er;
  const go = (r, id) => { location.hash = r; setTimeout(() => { const el = id && document.getElementById(id); if (el) el.scrollIntoView({ behavior: reduced() ? 'auto' : 'smooth', block: 'start' }); else window.scrollTo({ top: 0, behavior: reduced() ? 'auto' : 'smooth' }); }, 350); };
  const requestRef = useRef(), verifyRef = useRef(), toggleHoldRef = useRef();
  const DEMO = [
    { t: 'Insert two records', cmd: 'forgetlsm insert S000001 CGPA 9.2 --valid-from 2027-01-01 --retention-until 2027-06-30 && forgetlsm insert S000001 NOTE "Meet advisor" --retention-until 2027-03-31', say: 'One student, two records, each with a retention date. Every write is stamped with when it is valid and when the database learned it.', act: async () => { setClock('2027-01-01'); setStage(1); setQd({ v: '2027-02-01', k: '2027-03-06' }); go('timeline'); } },
    { t: 'Correct the CGPA', cmd: 'forgetlsm clock advance 68 && forgetlsm correct S000001 CGPA 9.5 --valid-from 2027-03-01', say: 'A correction never overwrites. The old answer is closed and two new versions appear. That is the three rectangles.', act: async () => { setClock('2027-03-10'); setStage(2); go('timeline'); } },
    { t: 'Ask two ways', cmd: 'forgetlsm read --mode bitemporal S000001 CGPA --valid 2027-03-05 --known 2027-03-06   # then --known 2027-03-11', say: 'Known as of March 6 the answer is 9.2, because the correction did not exist yet. Known as of March 11 it is 9.5. History stays answerable.', act: async () => { setQd({ v: '2027-03-05', k: '2027-03-06' }); go('timeline'); await sleep(2600); setQd({ v: '2027-03-05', k: '2027-03-11' }); } },
    { t: 'Request erasure too early', cmd: 'forgetlsm clock advance 5 && forgetlsm erase request S000001', say: 'Both records are still in retention, so the request is postponed. The panel names each blocker and the day it will be checked again.', act: async () => { setClock('2027-03-15'); go('erasure'); await sleep(300); await requestRef.current(); } },
    { t: 'Place a hold and advance time', cmd: 'forgetlsm clock advance 78 && forgetlsm hold place S000001 --scope SUBJECT && forgetlsm clock advance 30', say: 'Retention ends on June 30, but a legal hold keeps the request postponed. The reason changes to HOLD_ACTIVE.', act: async () => { go('erasure', 'progress'); setClock('2027-06-01'); await sleep(700); await toggleHoldRef.current(true); await sleep(900); setClock('2027-07-01'); } },
    { t: 'Release the hold', cmd: 'forgetlsm hold release H1', say: 'Nothing blocks it now. The request is authorised and access is blocked in the same instant, then the key is removed and the data dissolves.', act: async () => { go('erasure', 'progress'); await toggleHoldRef.current(false); } },
    { t: 'Read it again', cmd: 'forgetlsm read --mode bitemporal S000001 CGPA ... ; forgetlsm token-status 7f3a…c901 ; forgetlsm correct S000001 CGPA 9.9 ...', say: 'The external ID no longer resolves, so the same query that returned 9.5 now finds nothing. Only the pseudonymous token still answers: ERASED, with the request and time.', act: async () => { go('timeline'); setOut('$ forgetlsm read ... S000001 CGPA --known 2027-03-11\nNOT_FOUND\n$ forgetlsm token-status 7f3a…c901\nERASED  request 1  erased_at 2027-07-01\n$ forgetlsm correct S000001 CGPA 9.9 ...\nNOT_FOUND\n(engine restarted: same answers)'); } },
    { t: 'Show the key directory', cmd: 'ls keys/', say: 'Before the request there was one key file for this student. Now the directory is empty, so any bytes left in the database are unreadable.', act: async () => { go('erasure', 'progress'); setOut('before (step 4):  7f3a9c1e5b2d4a60c1e8f3b7a2d94c01\nnow:              (empty)'); } },
    { t: 'Check the managed files', cmd: 'forgetlsm inspect-files 7f3a…c901', say: 'Cleanup rewrites the files until the scan finds the token nowhere. Hits go from a positive number to zero and only then does the request complete.', act: async () => { go('erasure', 'filecheck'); setOut('before cleanup:  SST hits 7, WAL hits 3\nafter cleanup:   SST hits 0, WAL hits 0\nstate: COMPLETED'); } },
    { t: 'Verify the audit log', cmd: 'forgetlsm verify-log   # then flip one byte in the log file and run it again', say: 'Every step of the procedure is in a hash chain. Change one byte and the check names the exact entry that broke.', act: async () => { go('erasure', 'audit'); await verifyRef.current(); await sleep(900); tamper(); await sleep(300); await verifyRef.current(); } },
  ];
  const stepDemo = async (n) => {
    if (busy || n >= DEMO.length) return;
    setBusy(true); setDemo(n); setOut('');
    try { await DEMO[n].act(); } finally { setBusy(false); }
  };
  const startDemo = () => { setDemo(-1); setBusy(false); reset(); setClock('2027-01-01'); setStage(0); setQd({ v: '2027-02-01', k: '2027-03-06' }); setOut(''); go('timeline'); };
  const endDemo = () => { setDemo(null); setStage(2); setOut(''); };
  useEffect(() => {
    if (demo === null) return;
    const f = (e) => { if (e.target.closest && e.target.closest('input,select,textarea')) return; if (e.key === 'ArrowRight') { e.preventDefault(); const w = erRef.current.phase === 'running' && erRef.current.step < 7; if (!w) stepDemo(demo + 1); } if (e.key === 'Escape') endDemo(); };
    addEventListener('keydown', f); return () => removeEventListener('keydown', f);
  });
  requestRef.current = request; verifyRef.current = verify; toggleHoldRef.current = toggleHold;
  const s = { stage, qd, setQd, rec, er, request, cancel, verify, tamper, audit, chain, vstate, badSeq };
  const nav = [['timeline', 'Record timeline'], ['erasure', 'Erasure panel'], ['results', 'Results'], ['ui-spec', 'UI build spec']];
  return <>
    <Backdrop />
    <div className={'app' + (demo !== null ? ' presenting' : '')}>
      <aside className="side">
        <div className="brand"><svg width="30" height="30" viewBox="0 0 30 30" aria-hidden="true"><rect x="3" y="4" width="24" height="5" rx="1.5" fill="none" stroke="#5d7487" /><rect x="3" y="12" width="17" height="5" rx="1.5" fill="#34c3b3" fillOpacity=".25" stroke="#34c3b3" /><rect x="3" y="20" width="24" height="5" rx="1.5" fill="none" stroke="#5d7487" strokeDasharray="3 2" /></svg><div><b>ForgetLSM</b><span>Erasure-aware bitemporal store</span></div></div>
        <nav className="nav" aria-label="Screens">{nav.map(([r, l]) => <a key={r} href={'#' + r} aria-current={route === r ? 'page' : undefined}>{l}</a>)}</nav>
        <div className="field"><label htmlFor="sub">Subject</label><select id="sub" className="ctl mono"><option>S000001</option></select></div>
        <div className="field"><label htmlFor="rec">Record</label><select id="rec" className="ctl" value={rec} onChange={(e) => setRec(e.target.value)}><option value="CGPA">CGPA</option><option value="NOTE">Advisory note</option></select></div>
        <div className="clockbox"><span className="lbl">Simulated clock</span><span className="mono">{clock}</span></div>
        <div className="proto"><h4>Prototype controls</h4><p>In the real tool these are CLI commands. They are here so you can try every state.</p>
          <div className="field"><label htmlFor="clk">Clock</label><select id="clk" className="ctl mono" value={clock} onChange={(e) => setClock(e.target.value)}>{CLOCKS.map((c) => <option key={c}>{c}</option>)}</select></div>
          <label className="chk"><input id="hold" type="checkbox" checked={hold} onChange={(e) => toggleHold(e.target.checked)} />Legal hold on subject</label>
          <button className="btn sm" onClick={reset}>Reset demo</button></div>
        <button className="btn primary" onClick={startDemo} disabled={demo !== null}>Start presenter mode</button>
        <div className="team">RVCE · DBMS Lab CD252IA<br />Sashank T · Sathvik K Y</div>
      </aside>
      <main className="main">
        {route === 'erasure' ? <Erasure s={s} /> : route === 'results' ? <Results /> : route === 'ui-spec' ? <Spec /> : <Timeline s={s} />}
        {(route === 'timeline' || route === 'results') && <ChainStrip audit={audit} chain={chain} vstate={vstate} />}
      </main>
    </div>
    {demo !== null && <PresenterBar demo={demo} DEMO={DEMO} busy={busy || (er.phase === 'running' && er.step < 7)} out={out} next={() => stepDemo(demo + 1)} restart={startDemo} end={endDemo} />}
  </>;
}
ReactDOM.createRoot(document.getElementById('root')).render(<App />);
