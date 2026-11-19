// Engine state from the bridge: GET /api/state, refreshed whenever the WebSocket reports a
// command or an audit event. The connection state drives the status bar.
import { useCallback, useEffect, useRef, useState } from 'react';
import { api, type EngineState } from './api';

export type Connection = 'connecting' | 'connected' | 'disconnected';

export interface EngineHandle {
  state: EngineState | null;
  connection: Connection;
  error: string | null;
  /** Increments on every engine change reported by the bridge; screens re-query on it. */
  revision: number;
  refresh: () => void;
}

export function useEngine(): EngineHandle {
  const [state, setState] = useState<EngineState | null>(null);
  const [connection, setConnection] = useState<Connection>('connecting');
  const [error, setError] = useState<string | null>(null);
  const [revision, setRevision] = useState(0);
  const timer = useRef<number | undefined>(undefined);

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
    const open = () => {
      setConnection('connecting');
      const proto = window.location.protocol === 'https:' ? 'wss' : 'ws';
      ws = new WebSocket(`${proto}://${window.location.host}/api/events`);
      ws.onopen = () => {
        setConnection('connected');
        refresh();
      };
      ws.onmessage = (m) => {
        let msg: { type?: string } = {};
        try {
          msg = JSON.parse(String(m.data));
        } catch {
          return;
        }
        if (msg.type === 'command' || msg.type === 'audit' || msg.type === 'demo') {
          // Coalesce bursts (a demo step sends many messages) into one refresh.
          window.clearTimeout(timer.current);
          timer.current = window.setTimeout(() => {
            refresh();
            setRevision((r) => r + 1);
          }, 150);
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

  return { state, connection, error, revision, refresh };
}
