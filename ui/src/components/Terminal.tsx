import { useCallback, useEffect, useRef, useState, type KeyboardEvent as ReactKeyboardEvent, type PointerEvent as ReactPointerEvent } from 'react';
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
const HEIGHT_KEY = 'forgetlsm.terminal.height';
export const TERMINAL_HEIGHT = { min: 120, max: 520, default: 240, step: 24 };
const CONNECTION_TEXT: Record<Connection, string> = {
  connecting: 'Connecting',
  connected: 'Engine connected',
  disconnected: 'Disconnected · retrying',
};

function stored<T>(key: string, parse: (s: string | null) => T): T {
  try {
    return parse(localStorage.getItem(key));
  } catch {
    return parse(null);
  }
}
function store(key: string, value: string) {
  try {
    localStorage.setItem(key, value);
  } catch {
    /* storage unavailable: the drawer just forgets */
  }
}
const clamp = (h: number) => Math.min(TERMINAL_HEIGHT.max, Math.max(TERMINAL_HEIGHT.min, Math.round(h)));

/** True when a key press belongs to a text field, so the shortcut must not steal it. */
function typing(target: EventTarget | null): boolean {
  const el = target as HTMLElement | null;
  if (!el) return false;
  return el.isContentEditable || ['INPUT', 'TEXTAREA', 'SELECT'].includes(el.tagName);
}

/**
 * The engine terminal (ADR-27 item 7a): every command the bridge ran (except the console's
 * own polling) with exactly what the CLI printed. By default a slim one-line bar showing the
 * last command; it expands on click or with the ` key (Ctrl+` inside a field), can be
 * resized by dragging or with the arrow keys on its handle, and remembers both.
 * The bar is also the status bar: connection, simulated day, demo progress.
 */
export function Terminal({ entries, onClear, connection, today, demoDone }: Props) {
  const [open, setOpen] = useState(() => stored(OPEN_KEY, (s) => s === 'true'));
  const [height, setHeight] = useState(() =>
    stored(HEIGHT_KEY, (s) => (s && Number.isFinite(Number(s)) ? clamp(Number(s)) : TERMINAL_HEIGHT.default)),
  );
  const body = useRef<HTMLDivElement>(null);
  const root = useRef<HTMLElement>(null);
  const drag = useRef<{ y: number; h: number } | null>(null);

  useEffect(() => store(OPEN_KEY, String(open)), [open]);
  // Publish the drawer's height (--terminal-h) so toasts sit just above it (Prompt 19).
  useEffect(() => {
    const el = root.current;
    if (!el) return;
    const set = () => document.documentElement.style.setProperty('--terminal-h', `${el.offsetHeight}px`);
    set();
    if (typeof ResizeObserver === 'undefined') return;
    const ro = new ResizeObserver(set);
    ro.observe(el);
    return () => ro.disconnect();
  }, []);
  useEffect(() => store(HEIGHT_KEY, String(height)), [height]);
  useEffect(() => {
    const el = body.current;
    if (el) el.scrollTop = el.scrollHeight;
  }, [entries, open]);

  const toggle = useCallback(() => setOpen((o) => !o), []);
  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      if (e.key !== '`' || e.altKey || e.metaKey) return;
      if (typing(e.target) && !e.ctrlKey) return;
      e.preventDefault();
      toggle();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [toggle]);

  const onPointerDown = (e: ReactPointerEvent<HTMLDivElement>) => {
    drag.current = { y: e.clientY, h: height };
    e.currentTarget.setPointerCapture?.(e.pointerId);
  };
  const onPointerMove = (e: ReactPointerEvent<HTMLDivElement>) => {
    if (drag.current) setHeight(clamp(drag.current.h + drag.current.y - e.clientY));
  };
  const onPointerUp = () => {
    drag.current = null;
  };
  const onHandleKey = (e: ReactKeyboardEvent<HTMLDivElement>) => {
    const d = e.key === 'ArrowUp' ? TERMINAL_HEIGHT.step : e.key === 'ArrowDown' ? -TERMINAL_HEIGHT.step : 0;
    if (d) {
      e.preventDefault();
      setHeight((h) => clamp(h + d));
    }
  };

  const copy = (text: string) => {
    void navigator.clipboard?.writeText(text).catch(() => undefined);
  };
  const last = entries[entries.length - 1];

  return (
    <section ref={root} className={'terminal' + (open ? ' open' : '')} aria-label="Engine terminal and status">
      {open && (
        <div
          className="terminal-handle"
          role="separator"
          aria-orientation="horizontal"
          aria-label="Resize the terminal"
          aria-valuemin={TERMINAL_HEIGHT.min}
          aria-valuemax={TERMINAL_HEIGHT.max}
          aria-valuenow={height}
          tabIndex={0}
          onPointerDown={onPointerDown}
          onPointerMove={onPointerMove}
          onPointerUp={onPointerUp}
          onKeyDown={onHandleKey}
        />
      )}
      <div className="terminal-bar">
        <button
          className="terminal-toggle"
          aria-expanded={open}
          aria-controls="terminal-body"
          aria-keyshortcuts="`"
          title={open ? 'Collapse the terminal (`)' : 'Expand the terminal (`)'}
          onClick={toggle}
        >
          <SquareTerminal aria-hidden="true" />
          <span>Engine terminal</span>
          <span className="count">{entries.length}</span>
          {open ? <ChevronDown aria-hidden="true" /> : <ChevronUp aria-hidden="true" />}
        </button>
        {!open && (
          <button className="terminal-last" onClick={toggle} aria-label="Last command; expand the terminal" title={last?.command}>
            {last ? (
              <>
                <span className={'rc-dot' + (last.rc !== 0 ? ' failed' : '')} aria-hidden="true" />
                <code className="truncate" data-testid="terminal-last">
                  {last.command}
                </code>
                <span className="last-out truncate">{last.text.split('\n')[0]}</span>
              </>
            ) : (
              <span className="last-out">No commands yet</span>
            )}
          </button>
        )}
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
      <div
        id="terminal-body"
        className="terminal-body"
        ref={body}
        hidden={!open}
        style={{ height }}
        tabIndex={0}
        aria-label="Engine commands and output"
      >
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
                {e.tamper && <span className="tag warn">copy of the log</span>}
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
