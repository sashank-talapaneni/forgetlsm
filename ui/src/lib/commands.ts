// Classifies the engine commands the bridge reports on WS /api/events (ADR-26 item 6).
// The bridge reports every command it runs, including the console's own polling of
// GET /api/state ("clock show", "erase list"). Re-querying on those would loop, and they
// would flood the terminal, so only commands that change the engine trigger a refresh,
// and the polling commands are left out of the terminal.

const MUTATING = [
  'insert', 'correct', 'retention set', 'hold place', 'hold release',
  'erase request', 'erase resume', 'erase cancel', 'clock advance', 'cleanup pause', 'cleanup run',
];
const BACKGROUND = ['clock show', 'erase list', 'log events'];

function words(command: string): string {
  return command.replace(/^forgetlsm\s+/, '').replace(/^--json\s+/, '');
}

const startsWithAny = (s: string, list: string[]) => list.some((p) => s === p || s.startsWith(p + ' '));

export function isMutating(command: string): boolean {
  return startsWithAny(words(command), MUTATING);
}

export function isBackground(command: string): boolean {
  return startsWithAny(words(command), BACKGROUND);
}

export interface TerminalEntry {
  n: number; // arrival order
  command: string;
  text: string;
  rc: number;
  status: string;
  demoStep?: number;
  /** verify-log run on a temporary copy of the audit log (tamper demo) */
  tamper?: boolean;
}
