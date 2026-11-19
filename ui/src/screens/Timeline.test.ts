import { describe, expect, it } from 'vitest';
import { readAllAsOf } from './Timeline';
import { ApiError, type Reply, type Version } from '../lib/api';

type Answer = Reply<{ versions: Version[] }>;
const reply = (id: string): Answer => ({ command: 'forgetlsm read ' + id, rc: 0, ok: true, status: 'OK', message: '', text: '', result: { versions: [] } });

describe('readAllAsOf', () => {
  it('starts every record read before any finishes (parallel, not one after another)', async () => {
    const started: string[] = [];
    const release: (() => void)[] = [];
    const read = (_ext: string, record: string) => {
      started.push(record);
      return new Promise<Answer>((resolve) => release.push(() => resolve(reply(record))));
    };
    const p = readAllAsOf('S1', ['a', 'b', 'c'], { v: '2027-03-05', k: '2027-03-06' }, read);
    await Promise.resolve();
    expect(started).toEqual(['a', 'b', 'c']);
    release.reverse().forEach((r) => r()); // finish out of order
    const out = await p;
    expect(Object.keys(out)).toEqual(['a', 'b', 'c']);
    expect(out.b.command).toBe('forgetlsm read b');
  });

  it("rejects with the bridge's field error", async () => {
    const read = () => Promise.reject(new ApiError(400, 'INVALID_INPUT', "'x' is not a date", 'v'));
    await expect(readAllAsOf('S1', ['a'], { v: 'x', k: '2027-01-01' }, read)).rejects.toMatchObject({ field: 'v' });
  });
});
