import { describe, expect, it, beforeEach } from 'vitest';
import { render, screen } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import { Terminal } from './Terminal';

const entries = [
  { n: 1, command: 'forgetlsm clock advance --to 2027-03-10', text: 'today 2027-03-10 (simulated)', rc: 0, status: 'OK' },
  { n: 2, command: 'forgetlsm describe NOPE', text: 'NOT_FOUND: unknown subject', rc: 1, status: 'NOT_FOUND', demoStep: 3 },
];

describe('Terminal drawer', () => {
  beforeEach(() => localStorage.clear());

  it('is open by default and shows each command with its exact output and exit status', () => {
    render(<Terminal entries={entries} onClear={() => undefined} connection="connected" today="2027-03-10" demoDone={3} />);
    const toggle = screen.getByRole('button', { name: /Engine terminal/ });
    expect(toggle).toHaveAttribute('aria-expanded', 'true');
    expect(screen.getByText('forgetlsm clock advance --to 2027-03-10')).toBeVisible();
    expect(screen.getByText('NOT_FOUND: unknown subject')).toBeVisible();
    expect(screen.getByText('exit 1')).toBeVisible();
    expect(screen.getByText('demo 3')).toBeVisible();
    expect(screen.getByRole('status')).toHaveTextContent('Simulated day 2027-03-10');
  });

  it('collapses, keeps the status bar, and remembers the choice', async () => {
    const user = userEvent.setup();
    const { unmount } = render(<Terminal entries={entries} onClear={() => undefined} connection="disconnected" today={null} demoDone={null} />);
    await user.click(screen.getByRole('button', { name: /Engine terminal/ }));
    expect(screen.getByRole('button', { name: /Engine terminal/ })).toHaveAttribute('aria-expanded', 'false');
    expect(screen.queryByText('NOT_FOUND: unknown subject')).not.toBeVisible();
    expect(screen.getByRole('status')).toHaveTextContent('Disconnected');
    unmount();
    render(<Terminal entries={entries} onClear={() => undefined} connection="connected" today={null} demoDone={null} />);
    expect(screen.getByRole('button', { name: /Engine terminal/ })).toHaveAttribute('aria-expanded', 'false');
  });

  it('explains itself when empty', () => {
    render(<Terminal entries={[]} onClear={() => undefined} connection="connected" today={null} demoDone={null} />);
    expect(screen.getByText(/appear here with their exact output/)).toBeVisible();
  });
});
