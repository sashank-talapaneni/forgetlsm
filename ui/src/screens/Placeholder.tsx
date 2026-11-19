import type { LucideIcon } from 'lucide-react';

interface Props {
  title: string;
  icon: LucideIcon;
  what: string;
  will: string[];
  when: string;
}

/** A screen that is planned but not built: what it will show, and when. */
export function Placeholder({ title, icon: Icon, what, will, when }: Props) {
  return (
    <>
      <header className="screen-head">
        <h1>{title}</h1>
        <span className="chip">Planned · {when}</span>
      </header>
      <section className="card placeholder">
        <div className="placeholder-icon" aria-hidden="true">
          <Icon />
        </div>
        <div>
          <h2>{what}</h2>
          <ul>
            {will.map((w) => (
              <li key={w}>{w}</li>
            ))}
          </ul>
          <p className="faint">This screen is not built yet. Everything it shows will come from the live engine.</p>
        </div>
      </section>
    </>
  );
}
