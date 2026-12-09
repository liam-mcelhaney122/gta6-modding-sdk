// Regenerates tachometer.svg and speedometer.svg from the default options. Run: node build.mjs
import { writeFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';
import G from './gauges.js';

const dir = dirname(fileURLToPath(import.meta.url));
const files = { 'tachometer.svg': G.buildTachometer(), 'speedometer.svg': G.buildSpeedometer() };
for (const [name, svg] of Object.entries(files)) {
  writeFileSync(join(dir, name), svg + '\n');
  console.log(`wrote ${name} (${svg.length} bytes)`);
}
