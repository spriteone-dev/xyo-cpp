import { spawn } from 'node:child_process';
import { chromium } from 'playwright-core';
const root = import.meta.dir;
const base = 'http://127.0.0.1:4399';
const server = spawn('bun', ['x', 'vite', '--host', '127.0.0.1', '--port', '4399', '--strictPort'], { cwd: root, stdio: 'pipe' });
let ready = false;
for (let i = 0; i < 100; i++) {
  try { if ((await fetch(base)).ok) { ready = true; break; } } catch {}
  await new Promise((r) => setTimeout(r, 100));
}
if (!ready) { console.error('vite failed'); server.kill(); process.exit(1); }
const browser = await chromium.launch(process.env.CHROME_BIN ? { executablePath: process.env.CHROME_BIN, args: ['--no-sandbox','--disable-dev-shm-usage'] } : { args: ['--no-sandbox','--disable-dev-shm-usage'] });
const page = await browser.newPage({ viewport: { width: 1280, height: 800 } });
await page.goto(base, { waitUntil: 'domcontentloaded', timeout: 120000 });
await page.getByTestId('main-tab-costumes').click({ timeout: 120000 });
await page.getByTestId('costume-paint-surface').waitFor({ state: 'visible', timeout: 60000 });
if (!(await page.getByTestId('bitmap-editor-canvas').isVisible())) {
  await page.getByRole('button', { name: 'ビットマップに変換' }).click();
  await page.getByTestId('bitmap-editor-canvas').waitFor({ state: 'visible', timeout: 60000 });
}
await page.getByLabel('Paint color', { exact: true }).first().fill('#ff0000');
async function dump(label) {
  const info = await page.evaluate(() => {
    const canvas = document.querySelector('[data-testid="bitmap-editor-canvas"]');
    const box = canvas.getBoundingClientRect();
    const surface = document.querySelector('[data-testid="costume-paint-surface"]').getBoundingClientRect();
    return {
      scaleStyle: canvas.parentElement.getAttribute('style').slice(0,160),
      canvasBox: { x: Math.round(box.x), y: Math.round(box.y), w: Math.round(box.width), h: Math.round(box.height) },
      surfaceBox: { x: Math.round(surface.x), y: Math.round(surface.y), w: Math.round(surface.width), h: Math.round(surface.height) },
      canvasWH: { w: canvas.width, h: canvas.height },
      sel: document.querySelectorAll('[data-testid="bitmap-selection"]').length,
    };
  });
  console.log('--- ' + label + ' --- ' + JSON.stringify(info));
  return info;
}
async function canvasSize() {
  return await page.evaluate(() => {
    const t = document.querySelector('[data-testid="bitmap-editor-canvas"]');
    return { w: t.width, h: t.height };
  });
}
async function snapshot() {
  return await page.evaluate(() => {
    const t = document.querySelector('[data-testid="bitmap-editor-canvas"]');
    return Array.from(t.getContext('2d').getImageData(0, 0, t.width, t.height).data);
  });
}
function changed(a, b) {
  let n = 0;
  for (let i = 0; i < a.length; i += 4) {
    const d = Math.abs(a[i]-b[i]) + Math.abs(a[i+1]-b[i+1]) + Math.abs(a[i+2]-b[i+2]) + Math.abs(a[i+3]-b[i+3]);
    if (d > 4) n++;
  }
  return n;
}
await dump('before-reset');
await page.getByRole('button', { name: 'Reset zoom' }).click();
await page.waitForTimeout(800);
await dump('after-reset');
const vis = await page.evaluate(() => {
  const canvas = document.querySelector('[data-testid="bitmap-editor-canvas"]');
  const r = canvas.getBoundingClientRect();
  const s = document.querySelector('[data-testid="costume-paint-surface"]').getBoundingClientRect();
  const vx0 = Math.max(r.left, s.left), vx1 = Math.min(r.right, s.right);
  const vy0 = Math.max(r.top, s.top), vy1 = Math.min(r.bottom, s.bottom);
  const toCx = (sx) => ((sx - r.left)/r.width)*canvas.width;
  const toCy = (sy) => ((sy - r.top)/r.height)*canvas.height;
  return { cx0: toCx(vx0), cx1: toCx(vx1), cy0: toCy(vy0), cy1: toCy(vy1) };
});
console.log('visible canvas rect: ' + JSON.stringify(vis));
const size = await canvasSize();
const fx0 = vis.cx0 + (vis.cx1-vis.cx0)*0.3, fy0 = vis.cy0 + (vis.cy1-vis.cy0)*0.35;
const fx1 = vis.cx0 + (vis.cx1-vis.cx0)*0.65, fy1 = vis.cy0 + (vis.cy1-vis.cy0)*0.6;
console.log('draw canvas pts: ' + JSON.stringify({fx0,fy0,fx1,fy1}));
async function toScreen(x, y) {
  const box = await page.getByTestId('bitmap-editor-canvas').boundingBox();
  const s = await canvasSize();
  return { x: box.x + (x / s.w) * box.width, y: box.y + (y / s.h) * box.height };
}
const a = await toScreen(fx0, fy0);
const b = await toScreen(fx1, fy1);
console.log('screen a/b: ' + JSON.stringify({a,b}));
console.log('hit a: ' + JSON.stringify(await page.evaluate((p) => {
  const el = document.elementFromPoint(p.x, p.y);
  return { tag: el.tagName, testid: el.getAttribute('data-testid') };
}, a)));
await page.getByTestId('bitmap-tool-rect').click();
const before = await snapshot();
await page.mouse.move(a.x, a.y);
await page.mouse.down();
await page.mouse.move(b.x, b.y, { steps: 12 });
await page.mouse.up();
await page.waitForTimeout(1200);
const after = await snapshot();
console.log('visible rect changedBytes=' + changed(before, after) + ' sel=' + await page.evaluate(() => document.querySelectorAll('[data-testid="bitmap-selection"]').length));
console.log('status=' + await page.evaluate(() => document.querySelector('header span.sr-only').textContent));
console.log('undoDisabled=' + await page.evaluate(() => document.querySelector('button[aria-label="Undo"]').disabled));
await dump('post-visible-rect');
await browser.close();
server.kill();
