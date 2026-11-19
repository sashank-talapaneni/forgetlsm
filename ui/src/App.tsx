import { useEffect, useState } from 'react';
import { useEngine, type Connection } from './lib/useEngine';
import { Timeline } from './screens/Timeline';
import { Placeholder } from './screens/Placeholder';

export const ROUTES = [
  { id: 'timeline', label: 'Timeline' },
  { id: 'records', label: 'Records' },
  { id: 'erasure', label: 'Erasure' },
  { id: 'audit', label: 'Audit chain' },
  { id: 'results', label: 'Results' },
  { id: 'demo', label: 'Demo' },
] as const;
type Route = (typeof ROUTES)[number]['id'];

function routeFromHash(): Route {
  const h = window.location.hash.replace(/^#\/?/, '');
  return (ROUTES.find((r) => r.id === h)?.id ?? 'timeline') as Route;
}

const CONNECTION_TEXT: Record<Connection, string> = {
  connecting: 'Connecting to the bridge…',
  connected: 'Connected to the engine',
  disconnected: 'Disconnected: retrying every 2 s',
};

export function App() {
  const [route, setRoute] = useState<Route>(routeFromHash);
  const engine = useEngine();
  useEffect(() => {
    const on = () => setRoute(routeFromHash());
    window.addEventListener('hashchange', on);
    return () => window.removeEventListener('hashchange', on);
  }, []);
  const s = engine.state;

  return (
    <div className="shell">
      <header className="topbar">
        <div className="brand">
          <span className="logo" aria-hidden="true">
            <i />
            <i />
            <i />
          </span>
          <div>
            <b>ForgetLSM</b>
            <span>Erasure-aware bitemporal store</span>
          </div>
        </div>
        {s && (
          <span className="chip">
            Configuration {s.engine.config}: encryption {s.engine.encrypt}, {s.engine.cleanup} cleanup
          </span>
        )}
      </header>

      <nav className="sidenav" aria-label="Screens">
        <ul>
          {ROUTES.map((r) => (
            <li key={r.id}>
              <a href={`#/${r.id}`} aria-current={route === r.id ? 'page' : undefined}>
                {r.label}
              </a>
            </li>
          ))}
        </ul>
      </nav>

      <main className="content" id="main">
        {route === 'timeline' && <Timeline engine={s} revision={engine.revision} />}
        {route === 'records' && (
          <Placeholder
            title="Records"
            what="Validated forms to insert a record, correct it, place or release a hold and set retention. Each action shows the CLI command and its exact output."
            prompt="Prompt 18"
          />
        )}
        {route === 'erasure' && (
          <Placeholder
            title="Erasure"
            what="Request an erasure and follow its seven steps with timestamps, postponement reasons, the key and the file-check hits."
            prompt="Prompt 18"
          />
        )}
        {route === 'audit' && (
          <Placeholder
            title="Audit chain"
            what="The hash-chained audit log: verify it link by link and see where a tampered entry breaks the chain."
            prompt="Prompt 18"
          />
        )}
        {route === 'results' && (
          <Placeholder
            title="Results"
            what="Plots of the measured benchmark runs (experiments E1 to E6)."
            prompt="the experiments phase (P9)"
          />
        )}
        {route === 'demo' && (
          <Placeholder
            title="Demo"
            what="Presenter mode: the ten demo steps, one click each, with the real CLI command and output."
            prompt="Prompt 18"
          />
        )}
      </main>

      <footer className="statusbar" role="status" aria-live="polite">
        <span className={'dot ' + engine.connection} aria-hidden="true" />
        <span>{CONNECTION_TEXT[engine.connection]}</span>
        <span className="sep" aria-hidden="true">|</span>
        <span>
          Simulated day <b className="mono">{s?.today ?? '…'}</b>
        </span>
        {s && (
          <>
            <span className="sep" aria-hidden="true">|</span>
            <span>
              Demo step {s.demo.done} of 10
            </span>
          </>
        )}
        {engine.error && <span className="status-error">{engine.error}</span>}
      </footer>
    </div>
  );
}
