import { describe, expect, it } from 'vitest';
import { isBackground, isMutating } from './commands';

describe('command classification', () => {
  it.each([
    'forgetlsm insert --ext S000001 --valid-from 2027-01-01 --retention-until 2027-06-30 --payload x',
    'forgetlsm correct --ext S1 --record 1 --valid-from 2027-03-01 --payload y',
    'forgetlsm erase request S000001 --stop-after block',
    'forgetlsm erase resume 1805068800000000',
    'forgetlsm hold release 7',
    'forgetlsm clock advance --to 2027-03-10',
    'forgetlsm cleanup run',
  ])('%s changes the engine', (c) => {
    expect(isMutating(c)).toBe(true);
    expect(isBackground(c)).toBe(false);
  });

  it.each(['forgetlsm clock show', 'forgetlsm erase list', 'forgetlsm log events --after-seq 4'])(
    '%s is the console polling: no refresh, not in the terminal',
    (c) => {
      expect(isMutating(c)).toBe(false);
      expect(isBackground(c)).toBe(true);
    },
  );

  it('treats reads as neither', () => {
    for (const c of ['forgetlsm read --mode history --ext S1 --record 1', 'forgetlsm describe S1', 'forgetlsm erase status 1']) {
      expect(isMutating(c)).toBe(false);
      expect(isBackground(c)).toBe(false);
    }
  });

  it('does not match a prefix of a longer word', () => {
    expect(isMutating('forgetlsm inserted')).toBe(false);
    expect(isBackground('forgetlsm clock showing')).toBe(false);
  });
});
