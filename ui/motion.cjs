#!/usr/bin/env node
'use strict';

/**
 * Offline spring curve sampler for ui/index.html (--settle and --lift CSS linear() easing).
 * Matches README.md: runtime has zero Node.js dependency; curves are pre-sampled into CSS.
 *
 * Usage:
 *   node ui/motion.cjs
 */

function sampleSpring({ stiffness, damping, mass = 1, durationMs = 600, steps = 24 }) {
  const dt = 0.001;
  const totalSteps = Math.ceil(durationMs);
  let x = 0;
  let v = 0;
  const values = [0];

  for (let ms = 1; ms <= totalSteps; ms++) {
    const force = -stiffness * (x - 1) - damping * v;
    const a = force / mass;
    v += a * dt;
    x += v * dt;
    values.push(x);
  }

  const sampled = [];
  for (let i = 0; i <= steps; i++) {
    const idx = Math.min(totalSteps, Math.round((i / steps) * totalSteps));
    sampled.push(Number(values[idx].toFixed(4)));
  }
  sampled[0] = 0;
  sampled[sampled.length - 1] = 1;
  return `linear(${sampled.join(', ')})`;
}

const curves = {
  settle: sampleSpring({ stiffness: 260, damping: 26, durationMs: 520, steps: 20 }),
  lift: sampleSpring({ stiffness: 320, damping: 24, durationMs: 480, steps: 20 }),
};

if (require.main === module) {
  for (const [name, css] of Object.entries(curves)) {
    console.log(`--${name}: ${css};`);
  }
}

module.exports = { sampleSpring, curves };
