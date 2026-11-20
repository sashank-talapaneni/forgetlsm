// Shared pieces of the Results screen's figures (Prompt 19 run view, Prompt 20 experiment view).
import { useLayoutEffect, useRef, useState, type ReactNode } from 'react';
import { FlaskConical } from 'lucide-react';

/** Width of an element, kept current with a ResizeObserver. */
export function useWidth<T extends HTMLElement>(): [React.RefObject<T>, number] {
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

export interface Tip {
  x: number;
  y: number;
  body: ReactNode;
}

/** A tooltip inside a figure, placed at a point in the figure's own coordinates. */
export function ChartTip({ tip, width }: { tip: Tip | null; width: number }) {
  if (!tip) return null;
  const left = Math.min(Math.max(8, tip.x + 14), Math.max(8, width - 300));
  return (
    <div className="chart-tip" role="status" style={{ left, top: tip.y + 14 }}>
      {tip.body}
    </div>
  );
}

export function Figure({
  id,
  title,
  caption,
  note,
  children,
  wide,
  chip = 'Pilot run, measured',
}: {
  chip?: string;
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
          <FlaskConical aria-hidden="true" /> {chip}
        </span>
      </div>
      <figcaption className="fig-label mono">{caption}</figcaption>
      {children}
      {note && <p className="fig-note faint">{note}</p>}
    </figure>
  );
}

export function Legend({ items }: { items: { label: string; color: string; dashed?: boolean }[] }) {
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

