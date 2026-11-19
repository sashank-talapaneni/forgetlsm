// Drives the console in headless Chromium at projector size (1280x720) and saves PNGs.
// Engine state comes from the real demo steps (POST /api/demo/:n on the bridge).
import { chromium } from 'playwright';

const out = process.argv[2];
const BASE = 'http://localhost:4173';
const demo = async (n) => {
  const r = await fetch(`${BASE}/api/demo/${n}`, { method: 'POST' });
  if (!r.ok) throw new Error(`demo step ${n}: ${r.status} ${await r.text()}`);
};
const browser = await chromium.launch();
const page = await browser.newPage({ viewport: { width: 1280, height: 720 } });
// Full shots grow the viewport to the page height, so the sticky header and status bar sit
// where a viewer sees them (a fullPage capture would paint them mid-page).
const shot = async (name, full = true) => {
  await page.waitForTimeout(400);
  if (full) {
    const h = await page.evaluate(() => document.documentElement.scrollHeight);
    await page.setViewportSize({ width: 1280, height: Math.max(720, h) });
    await page.waitForTimeout(200);
  }
  await page.screenshot({ path: `${out}/${name}.png` });
  await page.setViewportSize({ width: 1280, height: 720 });
  console.log('saved', name);
};
let loads = 0;
const timeline = async () => {
  await page.goto(`${BASE}/?load=${++loads}#/timeline`); // a fresh page, no state left over
  await page.getByText('Connected to the engine').waitFor();
};
const asOf = async (v, k) => {
  await page.getByLabel('Valid day (v)').fill(v);
  await page.getByLabel('Transaction day (k)').fill(k);
  await page.getByRole('button', { name: 'Read as of' }).click();
  await page.locator('.answer').first().waitFor();
};

await demo(0);
await demo(1);
await demo(2);
await timeline();
await page.locator('svg.grid').first().waitFor();
await shot('timeline-corrected');
await asOf('2027-03-05', '2027-03-06');
await shot('timeline-asof-before-correction');
await asOf('2027-03-05', '2027-03-11');
await shot('timeline-asof-after-correction');
await page.getByLabel('Valid day (v)').fill('2027-02-30');
await page.getByLabel('Transaction day (k)').fill('03/11/2027');
await page.getByRole('button', { name: 'Read as of' }).click();
await shot('timeline-validation', false);
await timeline();
await page.getByLabel('Subject ID').fill('bad id!');
await page.getByRole('button', { name: 'Show' }).click();
await shot('timeline-subject-validation', false);

await demo(3);
await demo(4);
await timeline();
await page.locator('.banner.amber').waitFor();
await shot('timeline-postponed');
await demo(5);
await demo(6);
await timeline();
await page.locator('.unreadable').waitFor();
await shot('timeline-access-blocked');
for (const n of [7, 8, 9]) await demo(n);
await timeline();
await page.getByText('erased, the ID no longer resolves').waitFor();
await shot('timeline-erased');

for (const r of ['records', 'erasure', 'audit', 'results', 'demo']) {
  await page.goto(`${BASE}/?load=${++loads}#/${r}`);
  await page.locator('h1').waitFor();
  await shot(`placeholder-${r}`, false);
}
await browser.close();
