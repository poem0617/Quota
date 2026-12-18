#!/usr/bin/env node
'use strict';

/**
 * Playwright UI verification harness for ui/index.html.
 * Usage (per README.md):
 *   npm install --prefix build --no-save playwright-core
 *   node tests/ui.cjs
 */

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

async function main() {
  const { chromium } = loadPlaywright();
  const uiUrl = pathToFileURL(path.join(__dirname, '..', 'ui', 'index.html')).href;

  const browser = await chromium.launch({ headless: true });
  try {
    const page = await browser.newPage({ viewport: { width: 1280, height: 800 } });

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
    const sent = await page.evaluate(() => window.__sentMessages);
    if (!sent.some((m) => m.type === 'ready')) {
      throw new Error('Expected UI to post `ready` message on DOMContentLoaded');
    }

    // 2. Push mock host state & verify rail renders all 4 providers
    await page.evaluate(() => {
      const now = Math.floor(Date.now() / 1000);
      window.__dispatchFromHost({
        type: 'state',
        key: true,
        usage: true,
        data: [
          { updated: now, metrics: [{ group: '5h', label: '5h', value: 82, unit: '%', reset: now + 3600 }], daily: [] },
          { updated: now, metrics: [], daily: [{ date: '2026-12-18', tokens: 12345 }] },
          { updated: now, metrics: [{ group: 'pro', label: 'Pro', value: 65, unit: '%', reset: now + 7200 }], daily: [] },
          { updated: now, metrics: [{ group: 'api', label: '余额', value: 42.5, unit: '¥', reset: 0 }], daily: [] },
        ],
      });
    });

    const itemCount = await page.locator('#rail .item').count();
    if (itemCount !== 4) {
      throw new Error(`Expected 4 provider items in rail, got ${itemCount}`);
    }

    // 3. Push mock approval queue & verify approval panel opens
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

    const sheetVisible = await page.locator('#sheet').isVisible();
    if (!sheetVisible) {
      throw new Error('Expected approval sheet to become visible on queue popup');
    }

    console.log('tests/ui.cjs: all UI checks passed');
  } finally {
    await browser.close();
  }
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
