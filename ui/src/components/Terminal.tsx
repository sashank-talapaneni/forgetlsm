import { useEffect, useRef, useState } from 'react';
import { ChevronDown, ChevronUp, Copy, Eraser, SquareTerminal } from 'lucide-react';
import type { TerminalEntry } from '../lib/commands';
import type { Connection } from '../lib/useEngine';

interface Props {
  entries: TerminalEntry[];
  onClear: () => void;
  connection: Connection;
  today: string | null;
  demoDone: number | null;
}

const OPEN_KEY = 'forgetlsm.terminal.open';
const CONNECTION_TEXT: Record<Connection, string> = {
  connecting: 'Connecting',
  connected: 'Engine connected',
  disconnected: 'Disconnected · retrying',
};

function initialOpen(): boolean {
  try {
    return localStorage.getItem(OPEN_KEY) !== 'false';
  } catch {
    return true;
  }
}

/**
 * The engine terminal: every command the bridge ran (except the console's own polling)
 * with exactly what the CLI printed. Pinned to the bottom, open by default, collapsible.
 * Its header is also the status bar: connection, simulated day, demo progress.
 */
export function Terminal({ entries, onClear, connection, today, demoDone }: Props) {
  const [open, setOpen] = useState(initialOpen);
  const body = useRef<HTMLDivElement>(null);
  useEffect(() => {
    try {
      localStorage.setItem(OPEN_KEY, String(open));
    } catch {
      /* ignore */
    }
  }, [open]);
  useEffect(() => {
    const el = body.current;
    if (el) el.scrollTop = el.scrollHeight;
  }, [entries, open]);

  const copy = (text: string) => {
    void navigator.clipboard?.writeText(text).catch(() => undefined);
  };

  return (
    <section className={'terminal' + (open ? ' open' : '')} aria-label="Engine terminal and status">
      <div className="terminal-bar">
        <button
          className="terminal-toggle"
          aria-expanded={open}
          aria-controls="terminal-body"
          onClick={() => setOpen((o) => !o)}
        >
          <SquareTerminal aria-hidden="true" />
          <span>Engine terminal</span>
          <span className="count">{entries.length}</span>
          {open ? <ChevronDown aria-hidden="true" /> : <ChevronUp aria-hidden="true" />}
        </button>
        <div className="status" role="status" aria-live="polite">
          <span className={'dot ' + connection} aria-hidden="true" />
          <span>{CONNECTION_TEXT[connection]}</span>
          <span className="sep" aria-hidden="true" />
          <span>
            Simulated day <b className="mono">{today ?? '—'}</b>
          </span>
          {demoDone !== null && (
            <>
              <span className="sep" aria-hidden="true" />
              <span>Demo step {demoDone}/10</span>
            </>
          )}
        </div>
        {open && entries.length > 0 && (
          <button className="btn ghost sm" onClick={onClear} aria-label="Clear the terminal">
            <Eraser aria-hidden="true" /> Clear
          </button>
        )}
      </div>
      <div id="terminal-body" className="terminal-body" ref={body} hidden={!open} tabIndex={0} aria-label="Engine commands and output">
        {entries.length === 0 ? (
          <p className="terminal-empty">
            Commands the engine runs appear here with their exact output: reads from this console, demo steps and
            other clients of the bridge.
          </p>
        ) : (
          entries.map((e) => (
            <div className={'entry' + (e.rc !== 0 ? ' failed' : '')} key={e.n}>
              <div className="cmd">
                <span className="prompt" aria-hidden="true">
                  $
                </span>
                <code>{e.command}</code>
                {e.demoStep !== undefined && <span className="tag">demo {e.demoStep}</span>}
                <button className="copy" onClick={() => copy(e.command)} aria-label={`Copy command: ${e.command}`}>
                  <Copy aria-hidden="true" />
                </button>
              </div>
              {e.text && <pre>{e.text}</pre>}
              {e.rc !== 0 && <span className="rc">exit {e.rc}</span>}
            </div>
          ))
        )}
      </div>
    </section>
  );
}
