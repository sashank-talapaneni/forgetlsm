// Engine state from the bridge: GET /api/state, refreshed when the WebSocket reports a
// command that changes the engine, an audit event or a demo step. Also keeps the engine
// terminal: the commands the bridge ran, minus the console's own polling (ADR-26 item 6).
import { useCallback, useEffect, useRef, useState } from 'react';
import { api, type EngineState } from './api';
import { isBackground, isMutating, type TerminalEntry } from './commands';

export type Connection = 'connecting' | 'connected' | 'disconnected';

export interface EngineHandle {
  state: EngineState | null;
  connection: Connection;
  error: string | null;
  /** Increments on every engine change; screens re-query on it. */
  revision: number;
  terminal: TerminalEntry[];
  clearTerminal: () => void;
  refresh: () => void;
}

const MAX_ENTRIES = 80;

interface WsMessage {
  type?: string;
  command?: string;
  text?: string;
  rc?: number;
  status?: string;
  demo_step?: number;
  tamper?: boolean;
}

export function useEngine(): EngineHandle {
  const [state, setState] = useState<EngineState | null>(null);
  const [connection, setConnection] = useState<Connection>('connecting');
  const [error, setError] = useState<string | null>(null);
  const [revision, setRevision] = useState(0);
  const [terminal, setTerminal] = useState<TerminalEntry[]>([]);
  const timer = useRef<number | undefined>(undefined);
  const seq = useRef(0);

  const refresh = useCallback(() => {
    api
      .state()
      .then((s) => {
        setState(s);
        setError(null);
      })
      .catch((e: Error) => setError(e.message));
  }, []);

  useEffect(() => {
    let ws: WebSocket | null = null;
    let closed = false;
    let retry: number | undefined;
    const changed = () => {
      // Coalesce bursts (a demo step sends many messages) into one refresh.
      window.clearTimeout(timer.current);
      timer.current = window.setTimeout(() => {
        refresh();
        setRevision((r) => r + 1);
      }, 150);
    };
    const open = () => {
      setConnection('connecting');
      const proto = window.location.protocol === 'https:' ? 'wss' : 'ws';
      ws = new WebSocket(`${proto}://${window.location.host}/api/events`);
      ws.onopen = () => {
        setConnection('connected');
        refresh();
      };
      ws.onmessage = (m) => {
        let msg: WsMessage = {};
        try {
          msg = JSON.parse(String(m.data));
        } catch {
          return;
        }
        if (msg.type === 'command' && msg.command) {
          if (!isBackground(msg.command)) {
            const entry: TerminalEntry = {
              n: ++seq.current,
              command: msg.command,
              text: msg.text ?? '',
              rc: msg.rc ?? 0,
              status: msg.status ?? '',
              demoStep: msg.demo_step,
              tamper: msg.tamper,
            };
            setTerminal((t) => [...t.slice(-(MAX_ENTRIES - 1)), entry]);
          }
          if (isMutating(msg.command)) changed();
        } else if (msg.type === 'audit' || msg.type === 'demo') {
          changed();
        }
      };
      ws.onclose = () => {
        setConnection('disconnected');
        if (!closed) retry = window.setTimeout(open, 2000);
      };
    };
    open();
    return () => {
      closed = true;
      window.clearTimeout(retry);
      window.clearTimeout(timer.current);
      ws?.close();
    };
  }, [refresh]);

  const clearTerminal = useCallback(() => setTerminal([]), []);
  return { state, connection, error, revision, terminal, clearTerminal, refresh };
}
