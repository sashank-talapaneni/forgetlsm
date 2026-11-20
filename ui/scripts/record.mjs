// Demo backup recording: the ten presenter steps in the UI from a clean start, 1440x900,
// recorded by headless Chromium (Playwright's recordVideo, its bundled ffmpeg, no system packages).
// Usage (via record.sh): node scripts/record.mjs OUT_FILE.webm
import { chromium } from 'playwright';
import { mkdtempSync, copyFileSync, rmSync, mkdirSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { tmpdir } from 'node:os';

const out = process.argv[2];
const BASE = 'http://localhost:4173';
const size = { width: 1440, height: 900 };
const vdir = mkdtempSync(join(tmpdir(), 'fl_rec_'));

// Clean start: restart the demo on fresh engine directories before the browser opens.
const r = await fetch(`${BASE}/api/demo/0`, { method: 'POST' });
if (!r.ok) throw new Error(`demo restart failed: ${r.status}`);

const browser = await chromium.launch();
const ctx = await browser.newContext({ viewport: size, deviceScaleFactor: 1, recordVideo: { dir: vdir, size } });
await ctx.addInitScript(() => {
  try {
    localStorage.clear();
    localStorage.setItem('forgetlsm.theme', 'dark');
  } catch {}
});
const page = await ctx.newPage();
const errors = [];
page.on('pageerror', (e) => errors.push(String(e)));

await page.goto(`${BASE}/#/demo`);
await page.getByText('Engine connected').waitFor();
await page.waitForTimeout(2000);
await page.getByRole('button', { name: /Presenter mode/ }).click();
await page.waitForTimeout(2500);
for (let n = 1; n <= 10; n++) {
  await page.keyboard.press('ArrowRight');
  await page.waitForFunction((k) => document.querySelectorAll('.demo-step.done').length >= k, n, { timeout: 120000 });
  const text = await page.locator('.demo-output pre').innerText();
  console.log(`step ${n}: ${text.split('\n').length} lines`);
  await page.waitForTimeout(6000); // time to read each step
}
await page.waitForTimeout(2000);
const video = page.video();
await ctx.close();
await browser.close();
mkdirSync(dirname(out), { recursive: true });
copyFileSync(await video.path(), out);
rmSync(vdir, { recursive: true, force: true });
console.log(`page errors: ${errors.length ? errors.join('; ') : 'none'}`);
console.log(`wrote ${out}`);
