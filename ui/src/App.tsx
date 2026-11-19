import { useEffect, useRef, useState } from 'react';
import {
  BarChart3,
  Database,
  Eraser,
  GanttChart,
  LayoutDashboard,
  Link2,
  Moon,
  Presentation,
  Sun,
  type LucideIcon,
} from 'lucide-react';
import { useEngine } from './lib/useEngine';
import { useTheme } from './design/theme';
import { Overview } from './screens/Overview';
import { Timeline } from './screens/Timeline';
import { Placeholder } from './screens/Placeholder';
import { Terminal } from './components/Terminal';
import { ToastProvider, useToast } from './components/Toasts';

export const ROUTES: { id: string; label: string; icon: LucideIcon }[] = [
  { id: 'overview', label: 'Overview', icon: LayoutDashboard },
  { id: 'timeline', label: 'Timeline', icon: GanttChart },
  { id: 'records', label: 'Records', icon: Database },
  { id: 'erasure', label: 'Erasure', icon: Eraser },
  { id: 'audit', label: 'Audit chain', icon: Link2 },
  { id: 'results', label: 'Results', icon: BarChart3 },
  { id: 'demo', label: 'Demo', icon: Presentation },
];

function routeFromHash(): string {
  const h = window.location.hash.replace(/^#\/?/, '');
  return ROUTES.find((r) => r.id === h)?.id ?? 'overview';
}

export function App() {
  return (
    <ToastProvider>
      <Shell />
    </ToastProvider>
  );
}

function Shell() {
  const [route, setRoute] = useState(routeFromHash);
  const [theme, toggleTheme] = useTheme();
  const engine = useEngine();
  const toast = useToast();
  const main = useRef<HTMLElement>(null);
  const lastConnection = useRef(engine.connection);

  useEffect(() => {
    const on = () => {
      setRoute(routeFromHash());
      main.current?.scrollTo({ top: 0 });
    };
    window.addEventListener('hashchange', on);
    return () => window.removeEventListener('hashchange', on);
  }, []);

  // Tell the presenter when the bridge goes away and comes back.
  useEffect(() => {
    const prev = lastConnection.current;
    lastConnection.current = engine.connection;
    if (prev === 'connected' && engine.connection === 'disconnected') {
      toast.show('error', 'Lost the bridge', 'Retrying every 2 seconds. Is the bridge running on port 8765?');
    } else if (prev === 'disconnected' && engine.connection === 'connected') {
      toast.show('success', 'Reconnected to the engine');
    }
  }, [engine.connection, toast]);

  const s = engine.state;
  const current = ROUTES.find((r) => r.id === route)!;

  return (
    <div className="shell">
      <a className="skip" href="#main">
        Skip to content
      </a>
      <aside className="sidenav">
        <div className="brand">
          <span className="logo" aria-hidden="true">
            <i />
            <i />
            <i />
          </span>
          <div>
            <b>ForgetLSM</b>
            <span>Erasure-aware storage</span>
          </div>
        </div>
        <nav aria-label="Screens">
          <ul>
            {ROUTES.map(({ id, label, icon: Icon }) => (
              <li key={id}>
                <a href={`#/${id}`} aria-current={route === id ? 'page' : undefined}>
                  <Icon aria-hidden="true" />
                  <span>{label}</span>
                </a>
              </li>
            ))}
          </ul>
        </nav>
        <div className="sidenav-foot">
          {s && (
            <div className="config-card" title="Engine configuration">
              <span className="config-letter">{s.engine.config}</span>
              <span>
                Encryption {s.engine.encrypt}
                <br />
                {s.engine.cleanup} cleanup
              </span>
            </div>
          )}
          <button
            className="btn ghost theme-toggle"
            onClick={toggleTheme}
            aria-label={theme === 'dark' ? 'Switch to the light theme' : 'Switch to the dark theme'}
          >
            {theme === 'dark' ? <Sun aria-hidden="true" /> : <Moon aria-hidden="true" />}
            {theme === 'dark' ? 'Light theme' : 'Dark theme'}
          </button>
        </div>
      </aside>

      <main className="content" id="main" ref={main} tabIndex={-1} aria-label={current.label}>
        <div className="screen-enter" key={route}>
          {route === 'overview' && <Overview engine={s} connection={engine.connection} />}
          {route === 'timeline' && <Timeline engine={s} revision={engine.revision} ready={engine.connection !== 'connecting'} />}
          {route === 'records' && (
            <Placeholder
              title="Records"
              icon={Database}
              when="Prompt 18"
              what="Create and change records with validated forms"
              will={[
                'Insert a record, correct it from a valid day onward',
                'Place and release SUBJECT or RECORD holds, set retention',
                'Errors next to each field; the CLI command and its output after every action',
              ]}
            />
          )}
          {route === 'erasure' && (
            <Placeholder
              title="Erasure"
              icon={Eraser}
              when="Prompt 18"
              what="Follow an erasure through its seven steps"
              will={[
                'Request an erasure, see postponement reasons and the recheck day',
                'Timestamps per step, the subject key disappearing, file-check hits',
                'Cancel a postponed request',
              ]}
            />
          )}
          {route === 'audit' && (
            <Placeholder
              title="Audit chain"
              icon={Link2}
              when="Prompt 18"
              what="Verify the hash-chained audit log link by link"
              will={['Each event with its hash and the previous hash', 'Verify lights the chain; a tampered link breaks red']}
            />
          )}
          {route === 'results' && (
            <Placeholder
              title="Results"
              icon={BarChart3}
              when="P9 experiments"
              what="Plots of the measured benchmark runs"
              will={['Experiments E1 to E6 across configurations A to D', 'Only measured runs; sample data is labelled']}
            />
          )}
          {route === 'demo' && (
            <Placeholder
              title="Demo"
              icon={Presentation}
              when="Prompt 18"
              what="Presenter mode: the ten demo steps, one click each"
              will={['The real CLI command and output for every step', 'Next, Restart, Exit; ArrowRight and Escape']}
            />
          )}
        </div>
      </main>

      <Terminal
        entries={engine.terminal}
        onClear={engine.clearTerminal}
        connection={engine.connection}
        today={s?.today ?? null}
        demoDone={s ? s.demo.done : null}
      />
    </div>
  );
}
