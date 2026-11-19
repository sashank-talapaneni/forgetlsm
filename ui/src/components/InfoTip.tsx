import { useId, type ReactNode } from 'react';
import { Info } from 'lucide-react';

/** A small info button; the explanation shows on hover and on keyboard focus. */
export function InfoTip({ label, children, below }: { label: string; children: ReactNode; below?: boolean }) {
  const id = useId();
  return (
    <span className={'tip' + (below ? ' below' : '')}>
      <button type="button" className="btn ghost sm icon" aria-label={label} aria-describedby={id}>
        <Info aria-hidden="true" />
      </button>
      <span role="tooltip" id={id} className="tip-body">
        {children}
      </span>
    </span>
  );
}
