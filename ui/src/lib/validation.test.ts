import { describe, expect, it } from 'vitest';
import {
  checkIntervalEnd,
  checkPayload,
  hasErrors,
  validateCorrect,
  validateErasure,
  validateHold,
  validateInsert,
  validateRelease,
  validateRetention,
} from './validation';

const CGPA = '{"field":"cgpa","value":9.2}';
const okInsert = { ext: 'S000001', valid_from: '2027-01-01', retention_until: '2027-06-30', policy_class: '0', payload: CGPA };

describe('insert form', () => {
  it('accepts the demo record', () => {
    expect(validateInsert(okInsert)).toEqual({});
  });
  it('names every missing or malformed field', () => {
    const e = validateInsert({ ext: '', valid_from: '2027-02-30', retention_until: '30/06/2027', policy_class: '7', payload: '' });
    expect(Object.keys(e).sort()).toEqual(['ext', 'payload', 'policy_class', 'retention_until', 'valid_from']);
    expect(e.valid_from).toMatch(/not a real calendar date/);
    expect(e.retention_until).toMatch(/YYYY-MM-DD/);
    expect(e.policy_class).toBe('The policy class is 0 or 1.');
  });
  it('wants the payload as a JSON object, like the bridge', () => {
    expect(checkPayload('9.2')).toMatch(/JSON object/);
    expect(checkPayload('[1,2]')).toMatch(/JSON object/);
    expect(checkPayload('{"field":"cgpa"')).toMatch(/JSON object/);
    expect(checkPayload('{"x":"' + 'a'.repeat(5000) + '"}')).toMatch(/at most 4096/);
    expect(checkPayload(CGPA)).toBeNull();
  });
});

describe('correction form and the half-open rule', () => {
  const ok = { record_id: '460482969600000000', valid_from: '2027-03-01', valid_to: '', payload: CGPA };
  it('allows an open end (blank valid_to)', () => {
    expect(validateCorrect(ok)).toEqual({});
  });
  it('wants valid_to strictly after valid_from, because [from, to) excludes its end', () => {
    expect(checkIntervalEnd('2027-03-01', '2027-04-01')).toBeNull();
    expect(checkIntervalEnd('2027-03-01', '2027-03-01')).toMatch(/after valid_from.*would be empty/);
    expect(checkIntervalEnd('2027-03-01', '2027-02-01')).toMatch(/after valid_from/);
    expect(checkIntervalEnd('2027-03-01', '2027-13-01')).toMatch(/not a real calendar date/);
  });
  it('needs a record and checks its ID', () => {
    expect(validateCorrect({ ...ok, record_id: '' }).record_id).toBe('Choose the record.');
    expect(validateCorrect({ ...ok, record_id: '12a' }).record_id).toMatch(/digits only/);
    expect(validateCorrect({ ...ok, record_id: '18446744073709551616' }).record_id).toMatch(/digits only/);
  });
});

describe('retention, holds, release, erasure', () => {
  it('retention needs a record and a date', () => {
    expect(validateRetention({ record_id: '1', retention_until: '2027-09-30' })).toEqual({});
    expect(Object.keys(validateRetention({ record_id: '', retention_until: 'soon' })).sort()).toEqual(['record_id', 'retention_until']);
  });
  it('a RECORD hold needs a record and a SUBJECT hold takes none', () => {
    expect(validateHold({ scope: 'SUBJECT', record_id: '' })).toEqual({});
    expect(validateHold({ scope: 'RECORD', record_id: '5' })).toEqual({});
    expect(validateHold({ scope: 'RECORD', record_id: '' }).record_id).toMatch(/record for a RECORD hold/);
    expect(validateHold({ scope: 'SUBJECT', record_id: '5' }).record_id).toMatch(/leave the record empty/);
    expect(validateHold({ scope: 'BOTH', record_id: '' }).scope).toBe('Scope must be SUBJECT or RECORD.');
  });
  it('release and erasure check their IDs', () => {
    expect(validateRelease({ hold_id: '' }).hold_id).toBe('Choose the hold.');
    expect(validateRelease({ hold_id: '17' })).toEqual({});
    expect(validateErasure({ ext: 'bad id!' }).ext).toMatch(/1 to 64 letters/);
    expect(hasErrors({ a: undefined })).toBe(false);
    expect(hasErrors({ a: 'x' })).toBe(true);
  });
});
