// Screenshots of the Results experiment tabs against a live bridge (Prompt 20).
//   node scripts/shot_results.mjs OUT_DIR TAB [TAB...]   (bridge on 8765, preview on 4173)
import { chromium } from 'playwright';
const [out, ...tabs] = process.argv.slice(2);
const b = await chromium.launch();
const p = await (await b.newContext({ viewport: { width: 1440, height: 900 } })).newPage();
const errs = [];
p.on('pageerror', (e) => errs.push(String(e)));
for (const t of tabs) {
  await p.goto('http://localhost:4173/#/results');
  await p.getByRole('tab', { name: t === 'PILOT' ? 'Pilot' : t }).click();
  await p.waitForTimeout(2500);
  await p.screenshot({ path: `${out}/results-${t}.png` });
  await p.mouse.wheel(0, 700);
  await p.waitForTimeout(800);
  await p.screenshot({ path: `${out}/results-${t}-2.png` });
}
console.log('page errors:', errs.length ? errs.join('; ') : 'none');
await b.close();
