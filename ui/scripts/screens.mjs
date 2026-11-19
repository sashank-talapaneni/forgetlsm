// Drives the console in headless Chromium against the live bridge and saves PNGs (ADR-26).
// Laptop sizes: 1440x900 (main) and 1280x720 (small window). Engine state comes from the
// real demo steps (POST /api/demo/:n). Also tabs through every screen and writes a
// keyboard-focus report (focus-audit.txt): every focused element must show an outline or ring.
import { chromium } from 'playwright';
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
const BASE = 'http://localhost:4173';
const ROUTES = ['overview', 'timeline', 'records', 'erasure', 'audit', 'results', 'demo'];
const demo = async (n) => {
  const r = await fetch(`${BASE}/api/demo/${n}`, { method: 'POST' });
  if (!r.ok) throw new Error(`demo step ${n}: ${r.status} ${await r.text()}`);
};

const browser = await chromium.launch();
const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 }, deviceScaleFactor: 1 });
const page = await ctx.newPage();
const errors = [];
page.on('pageerror', (e) => errors.push(String(e)));
page.on('console', (m) => m.type() === 'error' && errors.push(m.text()));

let loads = 0;
const go = async (route, theme = 'dark') => {
  await page.goto(`${BASE}/?load=${++loads}#/${route}`);
  await page.evaluate((t) => localStorage.setItem('forgetlsm.theme', t), theme);
  await page.reload();
  await page.getByText('Engine connected').waitFor();
};
// Animations take at most 300 ms; the bridge delivers events to the terminal once a second.
const settle = () => page.waitForTimeout(1300);
const shot = async (name) => {
  await settle();
  await page.screenshot({ path: `${out}/${name}.png` });
  console.log('saved', name);
};
const asOf = async (v, k) => {
  await page.getByLabel('Valid day (v)').fill(v);
  await page.getByLabel('Transaction day (k)').fill(k);
  await page.getByRole('button', { name: 'Read as of' }).click();
  await page.locator('.answer').first().waitFor();
};

// ---- empty engine
await demo(0);
await go('overview');
await shot('1440-overview-empty');
await go('timeline');
await page.locator('.unreadable').waitFor();
await shot('1440-timeline-no-subject');

// ---- after steps 1-2: the corrected CGPA record
await demo(1);
await demo(2);
await go('timeline');
await page.locator('svg.grid').first().waitFor();
await shot('1440-timeline');
await asOf('2027-03-05', '2027-03-06');
await shot('1440-timeline-asof-before-correction');
await asOf('2027-03-05', '2027-03-11');
await shot('1440-timeline-asof-after-correction');
await page.getByRole('tab', { name: /All records/ }).click();
await shot('1440-timeline-all-records');
await page.locator('.content').evaluate((el) => el.scrollTo({ top: 0 }));
await page.getByRole('tab', { name: /cgpa/ }).click();
await page.locator('.content').evaluate((el) => el.scrollTo({ top: el.scrollHeight }));
await shot('1440-timeline-version-table');
await go('timeline');
await page.getByLabel('Valid day (v)').fill('2027-02-30');
await page.getByLabel('Transaction day (k)').fill('03/11/2027');
await page.getByRole('button', { name: 'Read as of' }).click();
await page.getByLabel('Subject ID').fill('bad id!');
await page.getByRole('button', { name: 'Show' }).click();
await shot('1440-timeline-validation');
await go('timeline', 'light');
await page.locator('svg.grid').first().waitFor();
await asOf('2027-03-05', '2027-03-06');
await shot('1440-light-timeline');

// ---- steps 3-4: erasure postponed
await demo(3);
await demo(4);
await go('overview');
await shot('1440-overview');
await go('overview', 'light');
await shot('1440-light-overview');
await go('timeline');
await page.locator('.banner.amber').waitFor();
await shot('1440-timeline-postponed');

// ---- steps 5-6: access blocked (paused after the block)
await demo(5);
await demo(6);
await go('timeline');
await page.locator('.unreadable').waitFor();
await shot('1440-timeline-access-blocked');

// ---- steps 7-9: erased
for (const n of [7, 8, 9]) await demo(n);
await go('timeline');
await page.getByText('erased, the ID no longer resolves').waitFor();
await shot('1440-timeline-erased');
await go('overview');
await shot('1440-overview-completed');

for (const r of ['records', 'erasure', 'audit', 'results', 'demo']) {
  await go(r);
  await shot(`1440-placeholder-${r}`);
}

// ---- small window 1280x720
await page.setViewportSize({ width: 1280, height: 720 });
await go('overview');
await shot('1280-overview');
await demo(0);
await demo(1);
await demo(2);
await go('timeline');
await page.locator('svg.grid').first().waitFor();
await asOf('2027-03-05', '2027-03-06');
await shot('1280-timeline');
await page.getByRole('button', { name: /Engine terminal/ }).click();
await shot('1280-timeline-terminal-collapsed');
await page.getByRole('button', { name: /Engine terminal/ }).click();
await go('records');
await shot('1280-placeholder-records');

// ---- keyboard focus audit, every screen at 1440x900
await page.setViewportSize({ width: 1440, height: 900 });
const report = [];
let bad = 0;
for (const r of ROUTES) {
  await go(r);
  if (r === 'timeline') await page.locator('svg.grid').first().waitFor();
  await page.locator('body').click({ position: { x: 1, y: 1 } });
  const seen = new Set();
  report.push(`## ${r}`);
  for (let i = 0; i < 45; i++) {
    await page.keyboard.press('Tab');
    const f = await page.evaluate(() => {
      const el = document.activeElement;
      if (!el || el === document.body) return null;
      const cs = getComputedStyle(el);
      const ring = (cs.outlineStyle !== 'none' && parseFloat(cs.outlineWidth) > 0) || cs.boxShadow !== 'none';
      const label = (el.getAttribute('aria-label') || el.textContent || el.getAttribute('name') || el.id || '').trim().replace(/\s+/g, ' ').slice(0, 60);
      return { key: el.tagName + '|' + label, tag: el.tagName.toLowerCase(), label, ring };
    });
    if (!f) continue;
    if (seen.has(f.key)) break; // wrapped around
    seen.add(f.key);
    if (!f.ring) bad++;
    report.push(`${f.ring ? 'ok  ' : 'NONE'} ${f.tag} ${f.label}`);
  }
}
report.unshift(`Keyboard focus audit (Tab through each screen, 1440x900): ${bad} element(s) without a visible focus ring`, '');
writeFileSync(`${out}/focus-audit.txt`, report.join('\n') + '\n');
console.log(`focus audit: ${bad} without a ring`);
if (errors.length) console.log('page errors:\n' + errors.join('\n'));
await browser.close();
