// Drives the console in headless Chromium against the live bridge and saves PNGs (ADR-26,
// ADR-27). Laptop sizes: 1440x900 (main) and 1280x720. Engine state comes from the real demo
// steps, run through the Demo screen itself (so its outputs show), plus a few actions on the
// Records, Erasure and Audit screens. Also tabs through every screen and writes a keyboard
// focus report (focus-audit.txt): every focused element must show an outline or ring.
import { chromium } from 'playwright';
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
const BASE = 'http://localhost:4173';
const ROUTES = ['overview', 'timeline', 'records', 'erasure', 'audit', 'results', 'demo'];
const api = async (path, method = 'POST') => {
  const r = await fetch(`${BASE}${path}`, { method });
  if (!r.ok) throw new Error(`${path}: ${r.status} ${await r.text()}`);
  return r.json();
};

const browser = await chromium.launch();
const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 }, deviceScaleFactor: 1 });
const page = await ctx.newPage();
const errors = [];
page.on('pageerror', (e) => errors.push(String(e)));
page.on('console', (m) => m.type() === 'error' && !m.text().startsWith('Failed to load resource') && errors.push(m.text()));
page.on('response', (r) => r.status() >= 400 && errors.push(`${r.status()} ${r.request().method()} ${r.url().replace(BASE, '')}`));

let loads = 0;
const go = async (route, theme = 'dark') => {
  await page.goto(`${BASE}/?load=${++loads}#/${route}`);
  await page.evaluate((t) => localStorage.setItem('forgetlsm.theme', t), theme);
  await page.reload();
  await page.getByText('Engine connected').waitFor();
};
// Animations take at most 300 ms (the verify sweep about 1.5 s); events reach the terminal within a second.
const settle = (ms = 1300) => page.waitForTimeout(ms);
const shot = async (name, ms) => {
  await settle(ms);
  await page.screenshot({ path: `${out}/${name}.png` });
  console.log('saved', name);
};
const asOf = async (v, k) => {
  await page.getByLabel('Valid day (v)').fill(v);
  await page.getByLabel('Transaction day (k)').fill(k);
  await page.getByRole('button', { name: 'Read as of' }).click();
  await page.locator('.answer').first().waitFor();
};
/** Run demo steps on the Demo screen with the → key, waiting for each to finish. */
const demoSteps = async (upTo) => {
  await go('demo');
  for (;;) {
    const done = await page.locator('.demo-step.done').count();
    if (done >= upTo) break;
    await page.keyboard.press('ArrowRight');
    await page.waitForFunction((n) => document.querySelectorAll('.demo-step.done').length >= n, done + 1, { timeout: 120000 });
  }
  await page.locator('.demo-output pre').waitFor();
};

// ---- empty engine
await api('/api/demo/0');
await page.goto(`${BASE}/`);
await page.evaluate(() => {
  localStorage.clear();
  sessionStorage.clear();
});
await go('overview');
await shot('1440-overview-empty');
await go('records');
await page.locator('.subject-card .empty').waitFor();
await shot('1440-records-no-subject');
await go('demo');
await shot('1440-demo-start');

// ---- steps 1-2 through the Demo screen
await demoSteps(2);
await shot('1440-demo-step2');
await go('timeline');
await page.locator('svg.grid').first().waitFor();
await shot('1440-timeline');
await asOf('2027-03-05', '2027-03-06');
await shot('1440-timeline-asof-before-correction');
await asOf('2027-03-05', '2027-03-11');
await shot('1440-timeline-asof-after-correction');
await page.getByRole('button', { name: /Engine terminal/ }).click();
await shot('1440-terminal-expanded');
await page.getByRole('button', { name: /Engine terminal/ }).click();
await page.getByRole('tab', { name: /All records/ }).click();
await shot('1440-timeline-all-records');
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

// ---- Records: the subject, a validation failure, an insert for another subject
await go('records');
await page.locator('.records-table').waitFor();
await shot('1440-records');
await page.getByRole('tab', { name: 'Correct' }).click();
await page.locator('#cor-from').fill('2027-03-01');
await page.locator('#cor-to').fill('2027-03-01');
await page.locator('#cor-payload').fill('9.5');
await page.getByRole('button', { name: 'Store correction' }).click();
await shot('1440-records-validation');
await page.getByRole('tab', { name: 'Insert' }).click();
await page.locator('#ins-ext').fill('S000002');
await page.locator('#ins-payload').fill('{"field":"thesis","value":"submitted"}');
await page.getByRole('button', { name: 'Insert record' }).click();
await page.locator('.toast').first().waitFor();
await shot('1440-records-insert', 700);
await page.getByRole('tab', { name: 'Holds' }).click();
await shot('1440-records-holds');

// ---- steps 3-4: erasure postponed
await demoSteps(4);
await shot('1440-demo-step4');
await go('erasure');
await page.locator('.request-detail').waitFor();
await shot('1440-erasure-postponed');
await go('overview');
await shot('1440-overview');
await go('overview', 'light');
await shot('1440-light-overview');
await go('timeline');
await page.locator('.banner.amber').waitFor();
await shot('1440-timeline-postponed');

// ---- steps 5-6: access blocked, paused after the block
await demoSteps(6);
await go('erasure');
await page.locator('.request-detail.phase-paused').waitFor();
await shot('1440-erasure-paused');
await go('timeline');
await page.locator('.unreadable').waitFor();
await shot('1440-timeline-access-blocked');

// ---- steps 7-9: completed
await demoSteps(9);
await shot('1440-demo-step9');
await go('erasure');
await page.locator('.request-detail.phase-completed .marker').waitFor();
await shot('1440-erasure-completed');
await go('timeline');
await page.getByText('erased, the ID no longer resolves').waitFor();
await shot('1440-timeline-erased');
await go('overview');
await shot('1440-overview-completed');

// ---- Audit: verify (sweep), then the tamper demo on a copy at event #3
await go('audit');
await page.locator('.chain .block').first().waitFor();
await shot('1440-audit');
await page.getByRole('button', { name: 'Verify' }).click();
await page.locator('.verify-line').waitFor();
await shot('1440-audit-verified', 2200);
await page.locator('.chain [data-seq="3"] .block').first().click();
await page.getByRole('button', { name: /Tamper demo/ }).click();
await page.locator('.tamper').waitFor();
await shot('1440-audit-tamper');

// ---- step 10: the real log is edited by the demo itself (evaluation step 10)
await demoSteps(10);
await shot('1440-demo-step10');
await go('audit');
await page.locator('.chain .block').first().waitFor();
await page.getByRole('button', { name: 'Verify' }).click();
await page.locator('.verify-line.bad').waitFor();
await shot('1440-audit-broken', 2200);

// ---- a cancelled request (S000002, still under retention)
await go('erasure');
await page.locator('#er-ext').fill('S000002');
await page.getByRole('button', { name: 'Request erasure' }).click();
await page.locator('.request-detail.phase-postponed').waitFor();
await page.getByRole('button', { name: 'Cancel request' }).click();
await page.locator('.request-detail.phase-cancelled').waitFor();
await shot('1440-erasure-cancelled');
await page.locator('#er-ext').fill('');
await page.getByRole('button', { name: 'Request erasure' }).click();
await shot('1440-erasure-validation', 600);

// ---- presenter mode
await go('demo');
await page.getByRole('button', { name: /Presenter mode/ }).click();
await page.keyboard.press('ArrowLeft');
await shot('1440-demo-presenter');
await page.keyboard.press('Escape');

await go('results');
await page.locator('figure').first().waitFor({ timeout: 30000 }).catch(() => page.getByText('No measured runs yet').waitFor());
await shot('1440-results');

// ---- small window 1280x720
await page.setViewportSize({ width: 1280, height: 720 });
for (const r of ['overview', 'erasure', 'audit', 'demo']) {
  await go(r);
  await shot(`1280-${r}`);
}
await api('/api/demo/0');
await page.evaluate(() => sessionStorage.clear());
await api('/api/demo/1');
await api('/api/demo/2');
await go('timeline');
await page.locator('svg.grid').first().waitFor();
await asOf('2027-03-05', '2027-03-06');
await shot('1280-timeline');
await go('records');
await page.locator('.records-table').waitFor();
await shot('1280-records');

// ---- keyboard focus audit, every screen at 1440x900
await page.setViewportSize({ width: 1440, height: 900 });
const report = [];
let bad = 0;
for (const r of ROUTES) {
  await go(r);
  if (r === 'timeline') await page.locator('svg.grid').first().waitFor();
  await settle(600);
  await page.locator('body').click({ position: { x: 1, y: 1 } });
  const seen = new Set();
  report.push(`## ${r}`);
  for (let i = 0; i < 70; i++) {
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
if (errors.length) console.log('page errors:\n' + [...new Set(errors)].join('\n'));
await browser.close();
