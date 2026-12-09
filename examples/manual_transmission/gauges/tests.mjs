// Run: node tests.mjs
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';
import G from './gauges.js';

const dir = dirname(fileURLToPath(import.meta.url));
let pass = 0, fail = 0;
function check(name, cond, extra) {
  if (cond) { pass++; console.log('ok   - ' + name); }
  else { fail++; console.log('FAIL - ' + name + (extra ? ' :: ' + extra : '')); }
}
const near = (a, b, e = 1e-9) => Math.abs(a - b) < e;
const T = G.TACH_GEOMETRY, D = G.DIAL_GEOMETRY;

// geometry constants
check('tach arc: start -150, sweep 240, end 90', T.startDeg === -150 && T.sweepDeg === 240 && T.endDeg === 90 && T.startDeg + T.sweepDeg === T.endDeg);
check('dial arc: start -135, sweep 270, end 135', D.startDeg === -135 && D.sweepDeg === 270 && D.startDeg + D.sweepDeg === D.endDeg);
check('gauge radius 100, centre 110, view box 220', G.GAUGE_RADIUS === 100 && G.CENTER.x === 110 && G.CENTER.y === 110 && G.VIEWBOX === 220);
check('tick geometry ordered (outer > major inner < minor inner)', T.tickOuter > T.tickMinorInner && T.tickMinorInner > T.tickMajorInner && D.tickOuter > D.tickMinorInner && D.tickMinorInner > D.tickMajorInner);
check('geometry objects are frozen', Object.isFrozen(T) && Object.isFrozen(D) && Object.isFrozen(G.COLORS));
check('colours', G.COLORS.face === '#1a1f2e' && G.COLORS.grey === '#5a5f6a' && G.COLORS.white === '#f2f2f2' && G.COLORS.magenta === '#ff2d87');
check('font stack starts with Bahnschrift, no url()', /^'Bahnschrift'/.test(G.FONT_STACK) && !/url\(/.test(G.FONT_STACK));
const np = G.needlePolygon(T);
check('needle polygon: 4 points, tapered, points up', np.length === 4 && near(np[0].y, 110 - 57) && near(np[1].y, 110 - 97) && (np[2].x - np[1].x) > (np[3].x - np[0].x));

// valueToAngle (tachometer sweep)
const A = (v) => G.valueToAngle(v, 0, 9000, T.startDeg, T.endDeg);
check('min -> -150', near(A(0), -150));
check('max -> +90', near(A(9000), 90));
check('mid -> -30', near(A(4500), -30));
check('below min clamps', near(A(-500), -150));
check('above max clamps', near(A(99999), 90));
check('NaN -> sweepStart', near(A(NaN), -150));
check('Infinity -> sweepStart', near(A(Infinity), -150) && near(A(-Infinity), -150));
check('undefined/string -> sweepStart', near(A(undefined), -150) && near(A('5'), -150));
check('degenerate range -> sweepStart', near(G.valueToAngle(5, 10, 10, -150, 90), -150));
check('dial sweep: mid -> 0', near(G.valueToAngle(160, 0, 320, D.startDeg, D.endDeg), 0));
check('dial sweep: max -> 135', near(G.valueToAngle(400, 0, 320, D.startDeg, D.endDeg), 135));

// geometry helpers
const p = G.polar(100, 100, 10, 0);
check('polar 0 deg is up', near(p.x, 100) && near(p.y, 90));
const p90 = G.polar(0, 0, 10, 90);
check('polar 90 deg is right', near(p90.x, 10) && near(p90.y, 0, 1e-9));
const tl = G.tickLayout({ min: 0, max: 9000, majorStep: 1000, minorStep: 500, sweepStart: -150, sweepEnd: 90 });
check('tach tick counts (10 major, 9 minor)', tl.filter(t => t.major).length === 10 && tl.filter(t => !t.major).length === 9,
  JSON.stringify([tl.filter(t => t.major).length, tl.filter(t => !t.major).length]));
check('tach last tick at +90', near(tl[tl.length - 1].angle, 90) && near(tl[0].angle, -150));

// splitSpeed
const sp = (v) => JSON.stringify(G.splitSpeed(v));
check('splitSpeed 67 -> dim "0" + "67"', sp(67) === '{"dim":"0","bright":"67"}', sp(67));
check('splitSpeed 5 -> dim "00" + "5"', sp(5) === '{"dim":"00","bright":"5"}', sp(5));
check('splitSpeed 0 -> dim "00" + "0"', sp(0) === '{"dim":"00","bright":"0"}', sp(0));
check('splitSpeed 100 -> no dim', sp(100) === '{"dim":"","bright":"100"}', sp(100));
check('splitSpeed rounds 66.6 -> 67', sp(66.6) === '{"dim":"0","bright":"67"}', sp(66.6));
check('splitSpeed NaN/negative -> 0', sp(NaN) === sp(0) && sp(-5) === sp(0) && sp(Infinity) === sp(0) && sp('9') === sp(0));
check('splitSpeed clamps to 999', sp(5000) === '{"dim":"","bright":"999"}', sp(5000));

// XML well-formedness (tag balance, quoting, unique ids, no NaN)
function wellFormed(svg) {
  const stack = [];
  const re = /<(\/?)([A-Za-z][\w:-]*)((?:\s+[\w:-]+="[^"<]*")*)\s*(\/?)>/g;
  let pos = 0, m;
  while ((m = re.exec(svg))) {
    const between = svg.slice(pos, m.index);
    if (/[<>]/.test(between.replace(/&[a-z]+;/g, ''))) return 'stray angle bracket';
    pos = re.lastIndex;
    if (m[1]) { if (stack.pop() !== m[2]) return 'mismatched </' + m[2] + '>'; }
    else if (!m[4]) stack.push(m[2]);
  }
  if (svg.slice(pos).trim()) return 'trailing content';
  return stack.length ? 'unclosed ' + stack.join(',') : null;
}
function ids(svg) { return [...svg.matchAll(/\sid="([^"]+)"/g)].map(m => m[1]); }

const tach = G.buildTachometer();
const spd = G.buildSpeedometer();
for (const [name, svg, need] of [
  ['tachometer', tach, ['tachometer', 'needle', 'gear', 'gear-circle', 'speed-readout', 'speed-dim', 'speed-bright', 'speed-unit', 'shift-light', 'shift-light-glow', 'redzone', 'ticks-major', 'ticks-minor', 'labels']],
  ['speedometer', spd, ['speedometer', 'needle', 'speed-readout', 'speed-unit', 'speed-label', 'progress-arc', 'track-arc', 'center-circle', 'ticks-major', 'ticks-minor', 'labels']]
]) {
  check(name + ' well-formed', wellFormed(svg) === null, String(wellFormed(svg)));
  const got = ids(svg);
  check(name + ' ids unique', new Set(got).size === got.length);
  check(name + ' has required ids', need.every(i => got.includes(i)), need.filter(i => !got.includes(i)).join(','));
  check(name + ' no NaN/undefined', !/NaN|undefined|Infinity/.test(svg));
  check(name + ' no raster, no web font', !/<image|data:|@font-face|url\(/.test(svg));
  check(name + ' needle rotates about centre', /id="needle" transform="rotate\(-\d+ 110 110\)"/.test(svg));
  check(name + ' uses the colour palette', svg.includes('#ff2d87') && svg.includes('#5a5f6a') && svg.includes('#f2f2f2') && svg.includes('#1a1f2e'));
}
check('tach: initial readout is dim "00" + "0"', /id="speed-dim"[^>]*>00<\/tspan><tspan id="speed-bright"[^>]*>0</.test(tach));
check('tach: redzone is the thick magenta arc', new RegExp('id="redzone"[^>]*stroke="#ff2d87" stroke-width="' + (T.redlineStroke * 100) + '"').test(tach));
check('tach: redline numbers 8 and 9 are magenta, 7 is not',
  />8<\/text>/.test(tach) && /fill="#ff2d87">8</.test(tach) && /fill="#ff2d87">9</.test(tach) && /fill="#f2f2f2">7</.test(tach));
check('tach: labels run 0..9', [0, 1, 2, 3, 4, 5, 6, 7, 8, 9].every(n => new RegExp('>' + n + '</text>').test(tach)));
check('tach redzone omitted when redline >= max', !/id="redzone"/.test(G.buildTachometer({ redline: 9000 })));
check('opts change scale (max 12000)', /data-max="12000"/.test(G.buildTachometer({ maxRpm: 12000, redline: 10500 })));
check('tach unit label KM/H default, MPH on request', />KM\/H</.test(tach) && />MPH</.test(G.buildTachometer({ unit: 'mph' })) && /data-unit="mph"/.test(G.buildTachometer({ unit: 'mph' })));
check('needleColor option reaches the needle', /id="needle"[^>]*><path[^>]*fill="#00ff00"/.test(G.buildTachometer({ needleColor: '#00ff00' })) &&
  /id="needle"[^>]*><path[^>]*fill="#00ff00"/.test(G.buildSpeedometer({ needleColor: '#00ff00' })));
check('scale option scales width/height', /width="512" height="512"/.test(G.buildTachometer({ scale: 2 })) && /width="128" height="128"/.test(G.buildSpeedometer({ scale: 0.5 })) &&
  /width="256" height="256"/.test(G.buildTachometer({ scale: -3 })) && /width="256" height="256"/.test(G.buildSpeedometer({ scale: NaN })));
check('mph primary speedometer', /data-unit="mph"/.test(G.buildSpeedometer({ unit: 'mph' })) && /data-max="200"/.test(G.buildSpeedometer({ unit: 'mph' })));
check('unit text is escaped', !/<script/.test(G.buildSpeedometer({ unit: '<script>', label: '<script>' })));
check('colour option is escaped', !/"><script/.test(G.buildTachometer({ needleColor: '"><script>' })));

// Committed files equal default builder output
for (const [file, svg] of [['tachometer.svg', tach], ['speedometer.svg', spd]]) {
  let disk = '';
  try { disk = readFileSync(join(dir, file), 'utf8').trimEnd(); } catch (e) { /* reported below */ }
  check(file + ' matches default builder output', disk === svg);
}

// update() against a tiny fake DOM
function fakeRoot(svg, attrs) {
  const els = {};
  for (const id of ids(svg)) {
    const a = {};
    els['#' + id] = { setAttribute: (k, v) => { a[k] = v; }, getAttribute: (k) => a[k], textContent: '', a };
  }
  return { els, getAttribute: (k) => attrs[k], querySelector: (s) => els[s] || null };
}
const tr = fakeRoot(tach, { 'data-kind': 'tachometer', 'data-min': '0', 'data-max': '9000', 'data-sweep-start': '-150', 'data-sweep-end': '90', 'data-unit': 'km/h' });
G.update(tr, { rpm: 4500, gear: 3, shiftLight: true, speedKmh: 67 });
check('update tach needle (mid -> -30)', tr.els['#needle'].a.transform === 'rotate(-30 110 110)', tr.els['#needle'].a.transform);
check('update gear', tr.els['#gear'].textContent === '3');
check('update shift light on (dot and glow)', tr.els['#shift-light'].a['data-state'] === 'on' && tr.els['#shift-light-glow'].a['fill-opacity'] === '0.35');
check('update readout 67 -> "0" + "67"', tr.els['#speed-dim'].textContent === '0' && tr.els['#speed-bright'].textContent === '67');
G.update(tr, { speedKmh: 5 }); check('update readout 5 -> "00" + "5"', tr.els['#speed-dim'].textContent === '00' && tr.els['#speed-bright'].textContent === '5');
G.update(tr, { speedKmh: 0 }); check('update readout 0 -> "00" + "0"', tr.els['#speed-dim'].textContent === '00' && tr.els['#speed-bright'].textContent === '0');
G.update(tr, { speedKmh: NaN }); check('update readout NaN -> "00" + "0"', tr.els['#speed-dim'].textContent === '00' && tr.els['#speed-bright'].textContent === '0');
G.update(tr, { shiftLight: false }); check('update shift light off', tr.els['#shift-light'].a['data-state'] === 'off' && tr.els['#shift-light-glow'].a['fill-opacity'] === '0');
G.update(tr, { gear: 0 }); check('gear 0 -> N', tr.els['#gear'].textContent === 'N');
G.update(tr, { gear: -1 }); check('gear -1 -> R', tr.els['#gear'].textContent === 'R');
G.update(tr, { gear: 10 }); check('gear 10 -> "10"', tr.els['#gear'].textContent === '10');
G.update(tr, { rpm: NaN }); check('update NaN rpm -> -150', tr.els['#needle'].a.transform === 'rotate(-150 110 110)');
G.update(tr, { rpm: 99999 }); check('update huge rpm clamps to +90', tr.els['#needle'].a.transform === 'rotate(90 110 110)');
const trm = fakeRoot(G.buildTachometer({ unit: 'mph' }), { 'data-kind': 'tachometer', 'data-min': '0', 'data-max': '9000', 'data-sweep-start': '-150', 'data-sweep-end': '90', 'data-unit': 'mph' });
G.update(trm, { speedKmh: 160.9344 });
check('tach mph conversion (160.9344 km/h = 100 mph)', trm.els['#speed-dim'].textContent === '' && trm.els['#speed-bright'].textContent === '100');

const sr = fakeRoot(spd, { 'data-kind': 'speedometer', 'data-min': '0', 'data-max': '320', 'data-sweep-start': '-135', 'data-sweep-end': '135', 'data-unit': 'km/h' });
G.update(sr, { speedKmh: 160 });
check('update speedo needle + readout', sr.els['#needle'].a.transform === 'rotate(0 110 110)' && sr.els['#speed-readout'].textContent === '160');
const arcEnd = G.polar(110, 110, 94, 0);
check('progress arc recomputed (ends at top for half scale)', new RegExp('A94 94 0 0 1 ' + arcEnd.x + ' ' + +arcEnd.y.toFixed(2) + '$').test(sr.els['#progress-arc'].a.d), sr.els['#progress-arc'].a.d);
G.update(sr, { speedKmh: 0 });
check('progress arc at 0 is empty (moveto only)', /^M[\d. -]+$/.test(sr.els['#progress-arc'].a.d) && !/A/.test(sr.els['#progress-arc'].a.d), sr.els['#progress-arc'].a.d);
G.update(sr, { speedKmh: 1e6 });
check('progress arc clamps at full sweep', sr.els['#needle'].a.transform === 'rotate(135 110 110)' && /A94 94 0 1 1/.test(sr.els['#progress-arc'].a.d));
G.update(sr, { speedKmh: NaN });
check('speedo NaN -> needle at start, readout 0', sr.els['#needle'].a.transform === 'rotate(-135 110 110)' && sr.els['#speed-readout'].textContent === '0');

console.log(`\n${pass} passed, ${fail} failed`);
process.exit(fail ? 1 : 0);
