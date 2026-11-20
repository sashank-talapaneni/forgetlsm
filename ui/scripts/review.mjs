// Prompt 19 review run (ADR-28): against a fresh bridge + engine and the production build.
//   1. The ten demo steps through the Demo screen in presenter mode (→ key), a screenshot of
//      every step; restart with R R; the ten steps again with screenshots; the two runs'
//      outputs compared (token hex and timing lines masked, as scripts/demo_check.sh does).
//   2. Every screen at 1440x900 and 1280x720 (review round N), Results scrolled too.
//   3. The Results empty state (the real bridge's 404 for an experiment with no runs).
//   4. A keyboard focus audit of the Results screen.
// Usage (via review.sh): node scripts/review.mjs OUT_DIR ROUND
import { chromium } from 'playwright';
import { mkdirSync, writeFileSync } from 'node:fs';

const out = process.argv[2];
const round = process.argv[3] ?? '1';
mkdirSync(out, { recursive: true });
const BASE = 'http://localhost:4173';
const ROUTES = ['overview', 'timeline', 'records', 'erasure', 'audit', 'results', 'demo'];
const log = [];
const say = (s) => {
  console.log(s);
  log.push(s);
};

const browser = await chromium.launch();
const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 }, deviceScaleFactor: 1 });
const page = await ctx.newPage();
const errors = [];
page.on('pageerror', (e) => errors.push(String(e)));
page.on('console', (m) => m.type() === 'error' && !m.text().startsWith('Failed to load resource') && errors.push(m.text()));
page.on('response', (r) => r.status() >= 500 && errors.push(`${r.status()} ${r.request().method()} ${r.url().replace(BASE, '')}`));

let loads = 0;
const go = async (route) => {
  await page.goto(`${BASE}/?load=${++loads}#/${route}`);
  await page.getByText('Engine connected').waitFor();
};
const settle = (ms = 1300) => page.waitForTimeout(ms);
const shot = async (name, ms) => {
  await settle(ms);
  await page.screenshot({ path: `${out}/${name}.png` });
  say('saved ' + name);
};
const mask = (s) =>
  s
    .replace(/[0-9a-f]{32}/g, '<TOKEN>')
    .split('\n')
    .filter((l) => !/timing/i.test(l))
    .join('\n');

// ---------- 1. demo twice ----------
if (round === '1') {
  await fetch(`${BASE}/api/demo/0`, { method: 'POST' });
  await page.goto(`${BASE}/`);
  await page.evaluate(() => {
    localStorage.clear();
    sessionStorage.clear();
    localStorage.setItem('forgetlsm.theme', 'dark');
  });
  const runs = [];
  for (const run of [1, 2]) {
    await go('demo');
    await page.getByRole('button', { name: /Presenter mode/ }).click();
    const outputs = [];
    for (let n = 1; n <= 10; n++) {
      const t0 = Date.now();
      await page.keyboard.press('ArrowRight');
      await page.waitForFunction((k) => document.querySelectorAll('.demo-step.done').length >= k, n, { timeout: 120000 });
      await page.locator('.demo-output pre').waitFor();
      const text = await page.locator('.demo-output pre').innerText();
      outputs.push(text);
      const bad = /\(exit [1-9]|failed|ENGINE_UNAVAILABLE/.test(text) ? '  <-- check' : '';
      say(`run ${run} step ${n}: ${Date.now() - t0} ms, ${text.split('\n').length} lines${bad}`);
      await shot(`demo-run${run}-step${String(n).padStart(2, '0')}`, 900);
    }
    runs.push(outputs);
    if (run === 1) {
      await page.keyboard.press('r');
      await page.keyboard.press('r');
      await page.waitForFunction(() => document.querySelectorAll('.demo-step.done').length === 0, null, { timeout: 60000 });
      await shot('demo-after-restart', 900);
      await page.keyboard.press('Escape');
    }
  }
  let same = 0;
  for (let i = 0; i < 10; i++) {
    if (mask(runs[0][i]) === mask(runs[1][i])) same++;
    else {
      say(`step ${i + 1} differs between runs:`);
      const a = mask(runs[0][i]).split('\n');
      const b = mask(runs[1][i]).split('\n');
      for (let j = 0; j < Math.max(a.length, b.length); j++) if (a[j] !== b[j]) say(`  run1: ${a[j] ?? ''}\n  run2: ${b[j] ?? ''}`);
    }
  }
  say(`demo outputs identical in both runs (tokens and timing masked): ${same}/10`);
  writeFileSync(`${out}/demo-run1.txt`, runs[0].map((t, i) => `## step ${i + 1}\n${t}`).join('\n\n') + '\n');
  writeFileSync(`${out}/demo-run2.txt`, runs[1].map((t, i) => `## step ${i + 1}\n${t}`).join('\n\n') + '\n');
  await page.keyboard.press('Escape');
} else {
  // later rounds: the same finished demo, run through the bridge
  const step = async (n) => {
    const r = await fetch(`${BASE}/api/demo/${n}`, { method: 'POST' });
    if (!r.ok) throw new Error(`demo step ${n}: ${r.status}`);
  };
  await fetch(`${BASE}/api/demo/0`, { method: 'POST' });
  await page.goto(`${BASE}/`);
  await page.evaluate(() => {
    localStorage.clear();
    sessionStorage.clear();
    localStorage.setItem('forgetlsm.theme', 'dark');
  });
  for (let n = 1; n <= 3; n++) await step(n);
  // Records preview grid (labels) and a toast next to the top-right buttons, both sizes
  for (const [w, h] of [
    [1440, 900],
    [1280, 720],
  ]) {
    await page.setViewportSize({ width: w, height: h });
    await go('records');
    await page.locator('.record-preview svg.grid').waitFor();
    await shot(`round${round}-${w}-records-preview`);
    await page.getByRole('tab', { name: 'Insert' }).click();
    await page.locator('#ins-ext').fill(`S00000${w === 1440 ? 2 : 3}`);
    await page.locator('#ins-payload').fill('{"field":"thesis","value":"submitted"}');
    await page.getByRole('button', { name: 'Insert record' }).click();
    await page.locator('.toast').first().waitFor();
    await shot(`round${round}-${w}-records-toast`, 500);
  }
  await page.setViewportSize({ width: 1440, height: 900 });
  for (let n = 4; n <= 10; n++) await step(n);
}

// ---------- 2. every screen at both sizes (the engine holds the finished demo) ----------
for (const [w, h] of [
  [1440, 900],
  [1280, 720],
]) {
  await page.setViewportSize({ width: w, height: h });
  for (const r of ROUTES) {
    await go(r);
    if (r === 'results') await page.locator('figure').first().waitFor({ timeout: 30000 });
    if (r === 'audit') await page.locator('.chain .block').first().waitFor();
    await shot(`round${round}-${w}-${r}`);
    if (r === 'results' || r === 'timeline' || r === 'erasure') {
      const tall = await page.locator('.content').evaluate((el) => el.scrollHeight > el.clientHeight + 40);
      if (tall) {
        await page.locator('.content').evaluate((el) => el.scrollTo({ top: el.scrollHeight / 2 - el.clientHeight / 2, behavior: 'instant' }));
        await shot(`round${round}-${w}-${r}-middle`, 700);
        await page.locator('.content').evaluate((el) => el.scrollTo({ top: el.scrollHeight, behavior: 'instant' }));
        await shot(`round${round}-${w}-${r}-bottom`, 700);
      }
    }
  }
  // Results: tooltip on the erasure timeline and the latency chart
  await go('results');
  await page.locator('svg.gantt').waitFor({ timeout: 30000 });
  await settle(900);
  await page.locator('svg.gantt').evaluate((el) => el.scrollIntoView({ block: 'center', behavior: 'instant' }));
  await settle(300);
  const box = await page.locator('svg.gantt').boundingBox();
  await page.mouse.move(box.x + box.width * 0.35, box.y + box.height * 0.3);
  await shot(`round${round}-${w}-results-tooltip`, 400);
}

// Results: a censored run (A_1000, background cleanup), if present
await page.setViewportSize({ width: 1440, height: 900 });
await go('results');
await page.locator('figure').first().waitFor({ timeout: 30000 });
const a = page.getByRole('button', { name: 'A_1000' });
if (await a.count()) {
  await a.click();
  await page.locator('svg.gantt').waitFor({ timeout: 30000 });
  await page.locator('svg.gantt').evaluate((el) => el.scrollIntoView({ block: 'center', behavior: 'instant' }));
  await shot(`round${round}-1440-results-A_1000`);
}

// ---------- 3. Results empty state ----------
await page.setViewportSize({ width: 1440, height: 900 });
await page.route('**/api/results/PILOT', (route) => route.continue({ url: `${BASE}/api/results/E6` }));
await go('results');
await page.getByText('No measured runs yet').waitFor();
await shot(`round${round}-1440-results-empty`);
await page.unroute('**/api/results/PILOT');

// ---------- 4. Results keyboard focus ----------
await go('results');
await page.locator('svg.gantt').waitFor({ timeout: 30000 });
await settle(800);
await page.locator('body').click({ position: { x: 1, y: 1 } });
const seen = new Set();
const report = [];
let bad = 0;
for (let i = 0; i < 80; i++) {
  await page.keyboard.press('Tab');
  const f = await page.evaluate(() => {
    const el = document.activeElement;
    if (!el || el === document.body) return null;
    const cs = getComputedStyle(el);
    const ring = (cs.outlineStyle !== 'none' && parseFloat(cs.outlineWidth) > 0) || cs.boxShadow !== 'none';
    const label = (el.getAttribute('aria-label') || el.textContent || el.id || '').trim().replace(/\s+/g, ' ').slice(0, 70);
    const tip = document.querySelector('.chart-tip')?.textContent?.slice(0, 60) ?? '';
    return { key: el.tagName + '|' + label, tag: el.tagName.toLowerCase(), label, ring, tip };
  });
  if (!f) continue;
  if (seen.has(f.key)) break;
  seen.add(f.key);
  if (!f.ring) bad++;
  report.push(`${f.ring ? 'ok  ' : 'NONE'} ${f.tag} ${f.label}${f.tip ? `   [tooltip: ${f.tip}]` : ''}`);
  if (f.tag === 'svg' && !seen.has('shot')) {
    seen.add('shot');
    await page.keyboard.press('ArrowDown');
    await page.keyboard.press('ArrowDown');
    await shot(`round${round}-1440-results-keyboard`, 400);
  }
}
report.unshift(`Results keyboard focus (Tab order, 1440x900): ${seen.size - (seen.has('shot') ? 1 : 0)} stops, ${bad} without a visible ring`, '');
writeFileSync(`${out}/results-focus-round${round}.txt`, report.join('\n') + '\n');
say(`results focus: ${bad} without a ring`);

say(errors.length ? 'page errors:\n' + [...new Set(errors)].join('\n') : 'page errors: none');
writeFileSync(`${out}/review-round${round}.log`, log.join('\n') + '\n');
await browser.close();
