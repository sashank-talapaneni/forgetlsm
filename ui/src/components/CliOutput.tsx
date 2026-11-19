/** A CLI command and exactly what it printed, as the engine returned them. */
export function CliOutput({ command, text, rc }: { command: string; text: string; rc: number }) {
  return (
    <details className="cli">
      <summary>
        CLI: <code>{command}</code>
      </summary>
      <pre>
        {'$ ' + command + '\n' + text + (rc !== 0 ? `\n(exit ${rc})` : '')}
      </pre>
    </details>
  );
}
