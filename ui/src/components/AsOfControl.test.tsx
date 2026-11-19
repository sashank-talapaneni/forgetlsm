import { describe, expect, it, vi } from 'vitest';
import { render, screen } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import { AsOfControl, validateAsOf } from './AsOfControl';

const setup = (props: Partial<Parameters<typeof AsOfControl>[0]> = {}) => {
  const onSubmit = vi.fn();
  render(<AsOfControl initial={{ v: '2027-03-05', k: '2027-03-06' }} onSubmit={onSubmit} {...props} />);
  const v = screen.getByLabelText('Valid day (v)') as HTMLInputElement;
  const k = screen.getByLabelText('Transaction day (k)') as HTMLInputElement;
  return { onSubmit, v, k, user: userEvent.setup() };
};

describe('validateAsOf', () => {
  it.each([
    ['', 'v', 'Enter the valid day as YYYY-MM-DD.'],
    ['2027/03/05', 'v', "'2027/03/05' is not in the form YYYY-MM-DD"],
    ['27-03-05', 'v', 'is not in the form YYYY-MM-DD'],
    ['2027-02-30', 'v', "'2027-02-30' is not a real calendar date."],
    ['2027-13-01', 'v', 'is not a real calendar date'],
    ['1969-12-31', 'v', 'Use a year from 1970 to 9999.'],
  ])('valid day %j gives a message', (value, field, msg) => {
    const e = validateAsOf({ v: value, k: '2027-03-06' });
    expect(e[field as 'v']).toContain(msg);
    expect(e.k).toBeUndefined();
  });

  it('checks the transaction day too and accepts leap days', () => {
    expect(validateAsOf({ v: '2028-02-29', k: '2027-02-29' })).toEqual({ k: "'2027-02-29' is not a real calendar date." });
    expect(validateAsOf({ v: ' 2027-03-05 ', k: '2027-03-11' })).toEqual({});
  });
});

describe('AsOfControl', () => {
  it('submits trimmed values when both fields are valid', async () => {
    const { onSubmit, user } = setup();
    await user.click(screen.getByRole('button', { name: 'Read as of' }));
    expect(onSubmit).toHaveBeenCalledWith({ v: '2027-03-05', k: '2027-03-06' });
  });

  it('blocks the read and shows each message next to its field', async () => {
    const { onSubmit, v, k, user } = setup();
    await user.clear(v);
    await user.clear(k);
    await user.type(k, '2027-02-30');
    await user.click(screen.getByRole('button', { name: 'Read as of' }));
    expect(onSubmit).not.toHaveBeenCalled();
    expect(v).toHaveAttribute('aria-invalid', 'true');
    expect(k).toHaveAttribute('aria-invalid', 'true');
    expect(v.getAttribute('aria-describedby')).toContain('asof-v-err');
    expect(document.getElementById('asof-v-err')).toHaveTextContent('Enter the valid day as YYYY-MM-DD.');
    expect(document.getElementById('asof-k-err')).toHaveTextContent("'2027-02-30' is not a real calendar date.");
  });

  it('validates on blur and clears the message once the value is fixed', async () => {
    const { v, user } = setup();
    await user.clear(v);
    await user.type(v, '2027-3-5');
    await user.tab();
    expect(screen.getByRole('alert')).toHaveTextContent('is not in the form YYYY-MM-DD');
    await user.clear(v);
    await user.type(v, '2027-03-05');
    expect(screen.queryByRole('alert')).toBeNull();
    expect(v).not.toHaveAttribute('aria-invalid');
  });

  it("shows the bridge's 400 message next to the field it names", () => {
    setup({ serverErrors: { k: "'2027-03-99' is not a transaction time: use YYYY-MM-DD or microseconds." } });
    const err = document.getElementById('asof-k-err');
    expect(err).toHaveTextContent('is not a transaction time');
    expect(screen.getByLabelText('Transaction day (k)')).toHaveAttribute('aria-invalid', 'true');
    expect(document.getElementById('asof-v-err')).toBeNull();
  });
});
