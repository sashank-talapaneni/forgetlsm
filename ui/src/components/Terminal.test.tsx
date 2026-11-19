import { describe, expect, it, beforeEach } from 'vitest';
import { fireEvent, render, screen } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import { Terminal, TERMINAL_HEIGHT } from './Terminal';

const entries = [
  { n: 1, command: 'forgetlsm clock advance --to 2027-03-10', text: 'today 2027-03-10 (simulated)', rc: 0, status: 'OK' },
  { n: 2, command: 'forgetlsm describe NOPE', text: 'NOT_FOUND: unknown subject', rc: 1, status: 'NOT_FOUND', demoStep: 3 },
];
const toggle = () => screen.getByRole('button', { name: /Engine terminal/ });

describe('Terminal drawer', () => {
  beforeEach(() => localStorage.clear());

  it('starts as a slim bar showing the last command (Prompt 18: no longer open by default)', () => {
    render(<Terminal entries={entries} onClear={() => undefined} connection="connected" today="2027-03-10" demoDone={3} />);
    expect(toggle()).toHaveAttribute('aria-expanded', 'false');
    expect(screen.getByTestId('terminal-last')).toHaveTextContent('forgetlsm describe NOPE');
    expect(screen.getByRole('status')).toHaveTextContent('Simulated day 2027-03-10');
  });

  it('expands to show each command with its exact output and exit status', async () => {
    const user = userEvent.setup();
    render(<Terminal entries={entries} onClear={() => undefined} connection="connected" today="2027-03-10" demoDone={3} />);
    await user.click(toggle());
    expect(toggle()).toHaveAttribute('aria-expanded', 'true');
    expect(screen.getByText('forgetlsm clock advance --to 2027-03-10')).toBeVisible();
    expect(screen.getByText('NOT_FOUND: unknown subject')).toBeVisible();
    expect(screen.getByText('exit 1')).toBeVisible();
    expect(screen.getByText('demo 3')).toBeVisible();
  });

  it('collapses again, keeps the status bar, and remembers the choice', async () => {
    const user = userEvent.setup();
    const { unmount } = render(<Terminal entries={entries} onClear={() => undefined} connection="disconnected" today={null} demoDone={null} />);
    await user.click(toggle());
    unmount();
    const second = render(<Terminal entries={entries} onClear={() => undefined} connection="connected" today={null} demoDone={null} />);
    expect(toggle()).toHaveAttribute('aria-expanded', 'true');
    await user.click(toggle());
    expect(toggle()).toHaveAttribute('aria-expanded', 'false');
    expect(document.getElementById('terminal-body')).not.toBeVisible();
    second.unmount();
    render(<Terminal entries={entries} onClear={() => undefined} connection="disconnected" today={null} demoDone={null} />);
    expect(toggle()).toHaveAttribute('aria-expanded', 'false');
    expect(screen.getByRole('status')).toHaveTextContent('Disconnected');
  });

  it('toggles with the ` key, but not while typing in a field', () => {
    render(
      <>
        <input aria-label="field" />
        <Terminal entries={entries} onClear={() => undefined} connection="connected" today={null} demoDone={null} />
      </>,
    );
    fireEvent.keyDown(window, { key: '`' });
    expect(toggle()).toHaveAttribute('aria-expanded', 'true');
    fireEvent.keyDown(screen.getByLabelText('field'), { key: '`' });
    expect(toggle()).toHaveAttribute('aria-expanded', 'true');
    fireEvent.keyDown(screen.getByLabelText('field'), { key: '`', ctrlKey: true });
    expect(toggle()).toHaveAttribute('aria-expanded', 'false');
  });

  it('resizes from its handle with the arrow keys, within limits, and remembers the height', async () => {
    const user = userEvent.setup();
    const { unmount } = render(<Terminal entries={entries} onClear={() => undefined} connection="connected" today={null} demoDone={null} />);
    await user.click(toggle());
    const handle = screen.getByRole('separator', { name: 'Resize the terminal' });
    expect(handle).toHaveAttribute('aria-valuenow', String(TERMINAL_HEIGHT.default));
    fireEvent.keyDown(handle, { key: 'ArrowUp' });
    expect(handle).toHaveAttribute('aria-valuenow', String(TERMINAL_HEIGHT.default + TERMINAL_HEIGHT.step));
    for (let i = 0; i < 40; i++) fireEvent.keyDown(handle, { key: 'ArrowDown' });
    expect(handle).toHaveAttribute('aria-valuenow', String(TERMINAL_HEIGHT.min));
    unmount();
    render(<Terminal entries={entries} onClear={() => undefined} connection="connected" today={null} demoDone={null} />);
    expect(screen.getByRole('separator')).toHaveAttribute('aria-valuenow', String(TERMINAL_HEIGHT.min));
  });

  it('explains itself when empty', async () => {
    const user = userEvent.setup();
    render(<Terminal entries={[]} onClear={() => undefined} connection="connected" today={null} demoDone={null} />);
    expect(screen.getByText('No commands yet')).toBeVisible();
    await user.click(toggle());
    expect(screen.getByText(/appear here with their exact output/)).toBeVisible();
  });
});
