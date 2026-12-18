#!/usr/bin/env node
'use strict';

/**
 * Playwright UI verification harness for ui/index.html.
 * Usage (per README.md):
 *   npm install --prefix build --no-save playwright-core
 *   node tests/ui.cjs
 */

const fs = require('fs');
const path = require('path');
const { pathToFileURL } = require('url');

function loadPlaywright() {
  const candidates = [
    path.join(__dirname, '..', 'build', 'node_modules', 'playwright-core'),
    'playwright-core',
  ];
  for (const id of candidates) {
    try {
      return require(id);
    } catch {
      // try next
    }
  }
  throw new Error(
    'playwright-core not found. Run: npm install --prefix build --no-save playwright-core',
  );
}

function findBrowserExecutable() {
  const candidates = [
    process.env.CHROME_PATH,
    '/usr/bin/google-chrome',
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
    'C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe',
    'C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe',
    'C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe',
  ].filter(Boolean);
  return candidates.find((p) => fs.existsSync(p));
}

async function main() {
  const { chromium } = loadPlaywright();
  const uiUrl = pathToFileURL(path.join(__dirname, '..', 'ui', 'index.html')).href;
  const executablePath = findBrowserExecutable();

  const browser = await chromium.launch({
    headless: true,
    ...(executablePath ? { executablePath } : {}),
  });

  const pageErrors = [];
  try {
    const page = await browser.newPage({ viewport: { width: 1280, height: 800 } });
    page.on('pageerror', (err) => pageErrors.push(err.message));

    await page.addInitScript(() => {
      const listeners = new Map();
      window.__sentMessages = [];
      window.__dispatchFromHost = (msg) => {
        for (const fn of listeners.get('message') || []) {
          fn({ data: msg });
        }
      };
      window.chrome = {
        webview: {
          postMessage(msg) {
            window.__sentMessages.push(msg);
          },
          addEventListener(type, fn) {
            if (!listeners.has(type)) listeners.set(type, []);
            listeners.get(type).push(fn);
          },
          releaseBuffer() {},
        },
      };
    });

    await page.goto(uiUrl, { waitUntil: 'domcontentloaded' });

    // 1. Verify UI sends initial `ready` handshake
    const sent1 = await page.evaluate(() => window.__sentMessages);
    if (!sent1.some((m) => m.type === 'ready')) {
      throw new Error('Expected UI to post `ready` message on DOMContentLoaded');
    }

    // 2. Push host prefs, place, and state (including 24-slot hourly trend)
    await page.evaluate(() => {
      const now = Math.floor(Date.now() / 1000);
      const hourly = Array(24).fill(null);
      hourly[21] = 90;
      hourly[22] = 86;
      hourly[23] = 82;

      window.__dispatchFromHost({
        type: 'prefs',
        wide: false,
        used: false,
        topmost: true,
        alerts: true,
        approvalPopups: true,
        order: [0, 1, 2, 3],
        hidden: [],
        groups: ['', '', '', ''],
      });
      window.__dispatchFromHost({ type: 'place', edge: 'right', anchor: 0.5, floating: false });
      window.__dispatchFromHost({
        type: 'state',
        key: true,
        usage: true,
        data: [
          {
            updated: now,
            metrics: [
              { group: 'codex', label: '5 小时窗口', value: 82, unit: '%', reset: now + 3600, hourly },
              { group: 'codex', label: '7 天周额度', value: 68, unit: '%', reset: now + 86400 * 5, hourly },
            ],
            daily: [{ date: '2026-12-18', tokens: 4321 }],
          },
          {
            updated: now,
            metrics: [{ group: 'relay', label: '中转剩余额度', value: 37.5, unit: '$', reset: 0, hourly }],
            daily: [{ date: '2026-12-18', tokens: 12345 }],
          },
          {
            updated: now,
            metrics: [{ group: 'antigravity', label: 'Gemini Pro', value: 65, unit: '%', reset: now + 7200, hourly }],
            daily: [],
          },
          {
            updated: now,
            metrics: [{ group: 'api', label: '阿里云代金券 (1张)', value: 268.5, unit: '¥', reset: 0, hourly }],
            daily: [],
          },
        ],
      });
    });

    const itemCount = await page.locator('#rail .item').count();
    if (itemCount !== 4) {
      throw new Error(`Expected 4 provider items in rail, got ${itemCount}`);
    }

    // 3. Open detail panel via host message & verify BOTH 5h and 7d weekly quotas render together
    await page.evaluate(() => window.__dispatchFromHost({ type: 'detail' }));
    if (!(await page.locator('#sheet').isVisible())) {
      throw new Error('Expected detail sheet to be visible');
    }
    const detailText = await page.locator('#sheet').innerText();
    if (!detailText.includes('5 小时窗口') || !detailText.includes('7 天周额度')) {
      throw new Error(`Expected Codex detail to show both 5h and 7d weekly quotas, got: ${detailText}`);
    }

    // 4. Open settings panel & verify `autostart` / `relay` / `usage` / `usageGuide` / `guide` / `clear` / `optics` buttons exist
    await page.evaluate(() => window.__dispatchFromHost({ type: 'settings' }));
    for (const act of ['autostart', 'relay', 'usage', 'usageGuide', 'guide', 'clear', 'optics']) {
      const count = await page.locator(`#sheet [data-act="${act}"]`).count();
      if (count !== 1) {
        throw new Error(`Expected settings button data-act="${act}" to exist`);
      }
    }

    // 5. Close settings (wait for close spring transition), push approval queue, and verify approval UI
    await page.evaluate(() => window.__dispatchFromHost({ type: 'close' }));
    await page.locator('#sheet').waitFor({ state: 'hidden', timeout: 3000 });
    await page.evaluate(() => {
      window.__dispatchFromHost({
        type: 'queue',
        popup: true,
        initial: true,
        queue: [
          {
            id: 'req-ui-1',
            provider: 'codex',
            reason: 'Bash',
            cwd: 'C:/Projects/Quota',
            command: 'git status',
          },
        ],
      });
    });

    const sheetText = await page.locator('#sheet').innerText();
    if (!sheetText.includes('git status') || !sheetText.includes('C:/Projects/Quota')) {
      throw new Error(`Expected approval sheet to show command and cwd, got: ${sheetText}`);
    }

    if (pageErrors.length > 0) {
      throw new Error(`Uncaught page errors: ${pageErrors.join('; ')}`);
    }

    console.log('tests/ui.cjs: all real-browser UI checks passed (0 page errors)');
  } finally {
    await browser.close();
  }
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
