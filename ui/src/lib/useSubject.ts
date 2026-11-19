// One subject from GET /api/query?ext= (describe plus every record's history), reloaded
// whenever the engine changes (revision) or on demand.
import { useCallback, useEffect, useState } from 'react';
import { api, isSubjectQuery, type Reply, type Subject, type SubjectQuery } from './api';

export type SubjectLoad =
  | { kind: 'loading' }
  | { kind: 'ok'; data: SubjectQuery }
  | { kind: 'unreadable'; reply: Reply<Subject> } // ERASED or NOT_FOUND
  | { kind: 'error'; message: string };

export function useSubject(ext: string | null, revision: number, ready = true) {
  const [load, setLoad] = useState<SubjectLoad>({ kind: 'loading' });
  const reload = useCallback(async () => {
    if (!ext) return;
    try {
      const r = await api.subject(ext);
      setLoad(isSubjectQuery(r) ? { kind: 'ok', data: r } : { kind: 'unreadable', reply: r });
    } catch (e) {
      setLoad({ kind: 'error', message: (e as Error).message });
    }
  }, [ext]);
  useEffect(() => {
    setLoad({ kind: 'loading' });
  }, [ext]);
  useEffect(() => {
    if (ready) void reload();
  }, [reload, revision, ready]);
  return { load, reload };
}

/** Days later as YYYY-MM-DD (UTC), for form defaults. */
export function addDays(day: string, n: number): string {
  const t = Date.parse(day + 'T00:00:00Z');
  if (Number.isNaN(t)) return day;
  return new Date(t + n * 86_400_000).toISOString().slice(0, 10);
}
