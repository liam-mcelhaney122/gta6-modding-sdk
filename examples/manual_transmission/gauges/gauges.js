/*
 * gauges.js - dependency-free tachometer / speedometer SVG builders.
 *
 * Works as a CommonJS module (Node), and as a classic <script> (sets window.Gauges).
 *
 * Style A (tachometer): big open analogue arc, 240 deg, open at the bottom right, gear in a thin
 *   circle, big italic digital speed with dim leading zeros under it.
 * Style B (speedometer): near-full round dial, 270 deg, magenta progress arc, big italic number in
 *   a centre circle, unit and label underneath.
 *
 * Angle convention: 0 deg points straight up (12 o'clock), positive is clockwise, which is the same
 * direction as SVG rotate(). Y points down.
 *
 * Every size is a fraction of the gauge radius R (GAUGE_RADIUS = 100 view-box units). The view box is
 * 220 x 220 with the centre at (110,110), so a native port with pixel radius `pr` multiplies every
 * fraction in TACH_GEOMETRY / DIAL_GEOMETRY by `pr` and adds the centre. See README.md.
 */
(function (root, factory) {
  if (typeof module === 'object' && module.exports) module.exports = factory();
  else root.Gauges = factory();
})(typeof self !== 'undefined' ? self : this, function () {
  'use strict';

  var GAUGE_RADIUS = 100;           // R, in view-box units
  var VIEWBOX = 220;
  var CX = 110;
  var CY = 110;
  var KMH_PER_MPH = 1.609344;
  var SKEW_DEG = -12;               // SVG skewX() applied to italic text; baseline stays fixed
  var BASE_PX = 256;                // default pixel size of the <svg> at scale 1
  var FONT_STACK = "'Bahnschrift','DIN Condensed','Arial Narrow',sans-serif";

  var COLORS = Object.freeze({
    face: '#1a1f2e',     // dark navy
    grey: '#5a5f6a',     // arcs, ticks, unit text
    dim: '#5a5f6a',      // dim leading zeros
    white: '#f2f2f2',    // text, gear circle, default needle
    magenta: '#ff2d87'   // redline, progress arc, shift light
  });

  /** Style A. All lengths are fractions of R unless the name says Deg. */
  var TACH_GEOMETRY = Object.freeze({
    startDeg: -150, sweepDeg: 240, endDeg: 90,        // arc runs lower-left, over the top, to 3 o'clock
    arcRadius: 0.95, arcStroke: 0.03,                 // grey arc, stroke centred on arcRadius
    redlineStroke: 0.055,                             // magenta arc, same radius, thicker
    tickOuter: 0.90, tickMajorInner: 0.82, tickMinorInner: 0.86,
    tickMajorWidth: 0.012, tickMinorWidth: 0.006,
    labelRadius: 0.74, labelFont: 0.12,               // numbers sit inside the arc, centred on the point
    needleInner: 0.57, needleOuter: 0.97,             // tapered bar, centre line along the angle
    needleHalfWidthInner: 0.006, needleHalfWidthOuter: 0.022,
    gearCircleRadius: 0.23, gearCircleStroke: 0.014, gearFont: 0.36,
    // Digit box: centre (cx,cy) relative to the gauge centre, 3 equal cells across `width`.
    digitBox: Object.freeze({ cx: 0.30, cy: 0.63, width: 1.10, cells: 3, font: 0.85 }),
    // Unit label: right aligned at (x,y) relative to the gauge centre.
    unitLabel: Object.freeze({ x: 0.95, y: 0.20, font: 0.20 }),
    shiftLight: Object.freeze({ x: 0, y: -0.45, radius: 0.045, glowRadius: 0.10, offOpacity: 0.18, glowOpacity: 0.35 }),
    faceRadius: 1.04
  });

  /** Style B. */
  var DIAL_GEOMETRY = Object.freeze({
    startDeg: -135, sweepDeg: 270, endDeg: 135,
    progressRadius: 0.94, progressStroke: 0.045,      // magenta arc from startDeg to the value
    trackStroke: 0.012,                               // dim full-sweep track under it
    tickOuter: 0.86, tickMajorInner: 0.78, tickMinorInner: 0.82,
    tickMajorWidth: 0.010, tickMinorWidth: 0.005,
    labelRadius: 0.67, labelFont: 0.105,
    needleInner: 0.44, needleOuter: 0.90,
    needleHalfWidthInner: 0.006, needleHalfWidthOuter: 0.010,
    centerCircleRadius: 0.44, centerCircleStroke: 0.016,
    numberFont: 0.42, numberY: 0.0,                   // number centred in the circle
    unitLabel: Object.freeze({ x: 0, y: 0.66, font: 0.11 }),
    nameLabel: Object.freeze({ x: 0, y: 0.89, font: 0.13 }),
    faceRadius: 1.04
  });

  // ---- pure geometry -------------------------------------------------------

  function num(v, fallback) { return (typeof v === 'number' && isFinite(v)) ? v : fallback; }

  /** Maps value in [min,max] to degrees in [sweepStart,sweepEnd]. Clamps; non-finite -> sweepStart. */
  function valueToAngle(value, min, max, sweepStart, sweepEnd) {
    var s0 = num(sweepStart, TACH_GEOMETRY.startDeg);
    var s1 = num(sweepEnd, TACH_GEOMETRY.endDeg);
    var lo = num(min, 0);
    var hi = num(max, 1);
    if (typeof value !== 'number' || !isFinite(value) || !(hi > lo)) return s0;
    var t = (value - lo) / (hi - lo);
    if (t < 0) t = 0; else if (t > 1) t = 1;
    return s0 + t * (s1 - s0);
  }

  /** Point at radius r from (cx,cy); angle 0 = up, clockwise positive. Y axis points down. */
  function polar(cx, cy, r, angleDeg) {
    var a = angleDeg * Math.PI / 180;
    return { x: cx + r * Math.sin(a), y: cy - r * Math.cos(a) };
  }

  /**
   * Tick list for a scale. Each entry: {value, angle, major}. Minor ticks that coincide with a
   * major tick are omitted.
   */
  function tickLayout(o) {
    var min = num(o.min, 0), max = num(o.max, 1);
    var major = o.majorStep, minor = o.minorStep;
    var s0 = num(o.sweepStart, TACH_GEOMETRY.startDeg), s1 = num(o.sweepEnd, TACH_GEOMETRY.endDeg);
    var eps = 1e-9, out = [], i, v;
    if (!(max > min)) return out;
    if (major > 0) {
      for (i = 0; (v = min + i * major) <= max + eps; i++) {
        out.push({ value: v, angle: valueToAngle(v, min, max, s0, s1), major: true });
      }
    }
    if (minor > 0) {
      for (i = 0; (v = min + i * minor) <= max + eps; i++) {
        var q = major > 0 ? (v - min) / major : 0.5;
        if (major > 0 && Math.abs(q - Math.round(q)) < 1e-6) continue;
        out.push({ value: v, angle: valueToAngle(v, min, max, s0, s1), major: false });
      }
    }
    out.sort(function (a, b) { return a.value - b.value; });
    return out;
  }

  /**
   * Splits a speed into the dim leading zeros and the bright digits of a 3-digit readout.
   * 67 -> {dim:'0', bright:'67'}; 5 -> {dim:'00', bright:'5'}; 0 -> {dim:'00', bright:'0'}.
   * Non-finite and negative -> 0; above 999 -> 999; fractions are rounded.
   */
  function splitSpeed(value, cells) {
    var n = (typeof value === 'number' && isFinite(value)) ? Math.round(value) : 0;
    var width = cells > 0 ? cells : 3;
    var cap = Math.pow(10, width) - 1;
    if (n < 0) n = 0; else if (n > cap) n = cap;
    var bright = String(n);
    var dim = '';
    for (var i = bright.length; i < width; i++) dim += '0';
    return { dim: dim, bright: bright };
  }

  /** The 4 corners of the tapered needle bar, pointing up (angle 0), view-box units. */
  function needlePolygon(g) {
    var r0 = g.needleInner * GAUGE_RADIUS, r1 = g.needleOuter * GAUGE_RADIUS;
    var w0 = g.needleHalfWidthInner * GAUGE_RADIUS, w1 = g.needleHalfWidthOuter * GAUGE_RADIUS;
    return [
      { x: CX - w0, y: CY - r0 }, { x: CX - w1, y: CY - r1 },
      { x: CX + w1, y: CY - r1 }, { x: CX + w0, y: CY - r0 }
    ];
  }

  // ---- string helpers ------------------------------------------------------

  function f(n) { return String(+n.toFixed(2)); }
  function R(frac) { return f(frac * GAUGE_RADIUS); }
  function esc(s) {
    return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
  }
  function rot(a) { return 'rotate(' + f(a) + ' ' + CX + ' ' + CY + ')'; }
  function fmtLabel(v) { return Math.abs(v - Math.round(v)) < 1e-9 ? String(Math.round(v)) : String(+v.toFixed(1)); }
  function fontAttrs(sizeFrac, weight) {
    return 'font-family="' + esc(FONT_STACK) + '" font-size="' + R(sizeFrac) + '" font-weight="' + (weight || 700) + '"';
  }
  function skewAt(fx, fy) {
    return 'translate(' + f(CX + fx * GAUGE_RADIUS) + ' ' + f(CY + fy * GAUGE_RADIUS) + ') skewX(' + SKEW_DEG + ')';
  }

  function tickPath(ticks, g, wantMajor) {
    var d = '';
    for (var i = 0; i < ticks.length; i++) {
      var t = ticks[i];
      if (t.major !== wantMajor) continue;
      var p0 = polar(CX, CY, g.tickOuter * GAUGE_RADIUS, t.angle);
      var p1 = polar(CX, CY, (t.major ? g.tickMajorInner : g.tickMinorInner) * GAUGE_RADIUS, t.angle);
      d += 'M' + f(p0.x) + ' ' + f(p0.y) + 'L' + f(p1.x) + ' ' + f(p1.y);
    }
    return d;
  }

  function labelsSvg(ticks, g, divisor, c, redlineValue) {
    var s = '';
    for (var i = 0; i < ticks.length; i++) {
      if (!ticks[i].major) continue;
      var p = polar(CX, CY, g.labelRadius * GAUGE_RADIUS, ticks[i].angle);
      var hot = redlineValue !== undefined && ticks[i].value >= redlineValue - 1e-9;
      s += '<text x="' + f(p.x) + '" y="' + f(p.y) + '" fill="' + (hot ? c.accent : c.text) + '">' +
        fmtLabel(ticks[i].value / divisor) + '</text>';
    }
    return '<g id="labels" ' + fontAttrs(g.labelFont, 700) + ' text-anchor="middle" dominant-baseline="central">' + s + '</g>';
  }

  /** Arc of radius rFrac*R from a0 to a1 (degrees). Zero-length arcs become a bare moveto (draws nothing). */
  function arcPath(rFrac, a0, a1) {
    var r = rFrac * GAUGE_RADIUS;
    var p0 = polar(CX, CY, r, a0), p1 = polar(CX, CY, r, a1);
    if (!(a1 - a0 > 0.05)) return 'M' + f(p0.x) + ' ' + f(p0.y);
    var large = (a1 - a0) > 180 ? 1 : 0;
    return 'M' + f(p0.x) + ' ' + f(p0.y) + 'A' + f(r) + ' ' + f(r) + ' 0 ' + large + ' 1 ' + f(p1.x) + ' ' + f(p1.y);
  }

  function palette(o) {
    var scale = num(o.scale, num(o.gaugeScale, 1));
    if (!(scale > 0)) scale = 1;
    var white = esc(o.text || COLORS.white);
    return {
      accent: esc(o.accent || COLORS.magenta),
      face: esc(o.face || COLORS.face),
      faceOpacity: num(o.faceOpacity, 0.9),
      grey: esc(o.grey || COLORS.grey),
      dim: esc(o.dim || COLORS.dim),
      text: white,
      needle: esc(o.needleColor || o.needle_color || o.text || COLORS.white),
      px: Math.round(num(o.size, BASE_PX) * scale * 100) / 100
    };
  }

  function unitInfo(u) {
    var k = (u === undefined || u === null) ? 'km/h' : String(u);
    var low = k.toLowerCase();
    if (low === 'mph') return { id: 'mph', label: 'MPH' };
    if (low === 'km/h' || low === 'kmh' || low === 'kph') return { id: 'km/h', label: 'KM/H' };
    return { id: k, label: k.toUpperCase() };
  }

  function head(id, title, c, g, data) {
    return '<svg xmlns="http://www.w3.org/2000/svg" id="' + id + '" viewBox="0 0 ' + VIEWBOX + ' ' + VIEWBOX +
      '" width="' + c.px + '" height="' + c.px + '" shape-rendering="geometricPrecision" role="img" aria-label="' + esc(title) + '"' + data + '>' +
      '<title>' + esc(title) + '</title>' +
      '<g id="face"><circle cx="' + CX + '" cy="' + CY + '" r="' + R(g.faceRadius) + '" fill="' + c.face +
      '" fill-opacity="' + c.faceOpacity + '"/></g>';
  }

  function needleSvg(c, g, angle) {
    var p = needlePolygon(g), d = '';
    for (var i = 0; i < p.length; i++) d += (i ? 'L' : 'M') + f(p[i].x) + ' ' + f(p[i].y);
    return '<g id="needle" transform="' + rot(angle) + '"><path d="' + d + 'Z" fill="' + c.needle + '"/></g>';
  }

  // ---- builders ------------------------------------------------------------

  /**
   * Style A. opts: maxRpm=9000, redline=7500, majorStep=1000, minorStep=500, labelDivisor=1000,
   *   unit='km/h'|'mph' (unit of the digital speed), accent, face, faceOpacity, grey, dim, text,
   *   needleColor, size=256 (px), scale=1 (multiplies size; the mod's gauge_scale setting).
   */
  function buildTachometer(opts) {
    var o = opts || {};
    var g = TACH_GEOMETRY;
    var max = num(o.maxRpm, 9000);
    if (!(max > 0)) max = 9000;
    var redline = num(o.redline, 7500);
    var majorStep = num(o.majorStep, 1000), minorStep = num(o.minorStep, 500);
    var divisor = num(o.labelDivisor, 1000) || 1000;
    var unit = unitInfo(o.unit);
    var c = palette(o);
    var ticks = tickLayout({ min: 0, max: max, majorStep: majorStep, minorStep: minorStep, sweepStart: g.startDeg, sweepEnd: g.endDeg });
    var hasRed = redline < max;
    var aRed = hasRed ? valueToAngle(redline, 0, max, g.startDeg, g.endDeg) : g.endDeg;

    var s = head('tachometer', 'Tachometer', c, g,
      ' data-kind="tachometer" data-min="0" data-max="' + f(max) + '" data-sweep-start="' + g.startDeg +
      '" data-sweep-end="' + g.endDeg + '" data-redline="' + f(redline) + '" data-unit="' + esc(unit.id) + '"');

    s += '<path id="arc" d="' + arcPath(g.arcRadius, g.startDeg, aRed) + '" fill="none" stroke="' + c.grey +
      '" stroke-width="' + R(g.arcStroke) + '"/>';
    if (hasRed) {
      s += '<path id="redzone" d="' + arcPath(g.arcRadius, aRed, g.endDeg) + '" fill="none" stroke="' + c.accent +
        '" stroke-width="' + R(g.redlineStroke) + '"/>';
    }
    s += '<path id="ticks-minor" d="' + tickPath(ticks, g, false) + '" stroke="' + c.grey + '" stroke-width="' + R(g.tickMinorWidth) + '" fill="none"/>';
    s += '<path id="ticks-major" d="' + tickPath(ticks, g, true) + '" stroke="' + c.grey + '" stroke-width="' + R(g.tickMajorWidth) + '" fill="none"/>';
    s += labelsSvg(ticks, g, divisor, c, hasRed ? redline : undefined);

    var sl = g.shiftLight;
    var slx = f(CX + sl.x * GAUGE_RADIUS), sly = f(CY + sl.y * GAUGE_RADIUS);
    s += '<circle id="shift-light-glow" cx="' + slx + '" cy="' + sly + '" r="' + R(sl.glowRadius) + '" fill="' + c.accent + '" fill-opacity="0"/>';
    s += '<circle id="shift-light" cx="' + slx + '" cy="' + sly + '" r="' + R(sl.radius) + '" fill="' + c.accent +
      '" fill-opacity="' + sl.offOpacity + '" data-state="off"/>';

    s += needleSvg(c, g, g.startDeg);

    s += '<g id="gear-indicator"><circle id="gear-circle" cx="' + CX + '" cy="' + CY + '" r="' + R(g.gearCircleRadius) +
      '" fill="none" stroke="' + c.text + '" stroke-width="' + R(g.gearCircleStroke) + '"/>' +
      '<text id="gear" transform="' + skewAt(0, 0) + '" ' + fontAttrs(g.gearFont, 800) + ' fill="' + c.text +
      '" text-anchor="middle" dominant-baseline="central">N</text></g>';

    var db = g.digitBox, ul = g.unitLabel;
    var sp = splitSpeed(0, db.cells);
    s += '<text id="speed-unit" transform="' + skewAt(ul.x, ul.y) + '" ' + fontAttrs(ul.font, 700) + ' fill="' + c.grey +
      '" text-anchor="end" dominant-baseline="central">' + esc(unit.label) + '</text>';
    s += '<text id="speed-readout" transform="' + skewAt(db.cx, db.cy) + '" ' + fontAttrs(db.font, 800) +
      ' textLength="' + R(db.width) + '" lengthAdjust="spacingAndGlyphs" text-anchor="middle" dominant-baseline="central">' +
      '<tspan id="speed-dim" fill="' + c.dim + '">' + sp.dim + '</tspan>' +
      '<tspan id="speed-bright" fill="' + c.text + '">' + sp.bright + '</tspan></text>';
    return s + '</svg>';
  }

  /**
   * Style B. opts: maxSpeed (320 for km/h, 200 for mph), unit='km/h'|'mph', majorStep (40 / 20),
   *   minorStep (20 / 10), label='SPEED', accent, face, faceOpacity, grey, text, needleColor,
   *   size=256 (px), scale=1.
   */
  function buildSpeedometer(opts) {
    var o = opts || {};
    var g = DIAL_GEOMETRY;
    var unit = unitInfo(o.unit);
    var mph = unit.id === 'mph';
    var max = num(o.maxSpeed, mph ? 200 : 320);
    if (!(max > 0)) max = mph ? 200 : 320;
    var majorStep = num(o.majorStep, mph ? 20 : 40), minorStep = num(o.minorStep, mph ? 10 : 20);
    var label = o.label !== undefined ? String(o.label) : 'SPEED';
    var c = palette(o);
    var ticks = tickLayout({ min: 0, max: max, majorStep: majorStep, minorStep: minorStep, sweepStart: g.startDeg, sweepEnd: g.endDeg });

    var s = head('speedometer', 'Speedometer', c, g,
      ' data-kind="speedometer" data-min="0" data-max="' + f(max) + '" data-sweep-start="' + g.startDeg +
      '" data-sweep-end="' + g.endDeg + '" data-unit="' + esc(unit.id) + '"');

    s += '<path id="track-arc" d="' + arcPath(g.progressRadius, g.startDeg, g.endDeg) + '" fill="none" stroke="' + c.grey +
      '" stroke-width="' + R(g.trackStroke) + '"/>';
    s += '<path id="progress-arc" d="' + arcPath(g.progressRadius, g.startDeg, g.startDeg) + '" fill="none" stroke="' + c.accent +
      '" stroke-width="' + R(g.progressStroke) + '"/>';
    s += '<path id="ticks-minor" d="' + tickPath(ticks, g, false) + '" stroke="' + c.text + '" stroke-opacity="0.6" stroke-width="' + R(g.tickMinorWidth) + '" fill="none"/>';
    s += '<path id="ticks-major" d="' + tickPath(ticks, g, true) + '" stroke="' + c.text + '" stroke-width="' + R(g.tickMajorWidth) + '" fill="none"/>';
    s += labelsSvg(ticks, g, 1, c, undefined);
    s += needleSvg(c, g, g.startDeg);

    s += '<circle id="center-circle" cx="' + CX + '" cy="' + CY + '" r="' + R(g.centerCircleRadius) + '" fill="' + c.face +
      '" fill-opacity="' + Math.max(c.faceOpacity, 0.0) + '" stroke="' + c.text + '" stroke-opacity="0.6" stroke-width="' + R(g.centerCircleStroke) + '"/>';
    s += '<text id="speed-readout" transform="' + skewAt(0, g.numberY) + '" ' + fontAttrs(g.numberFont, 800) + ' fill="' + c.text +
      '" text-anchor="middle" dominant-baseline="central">0</text>';
    s += '<text id="speed-unit" x="' + f(CX + g.unitLabel.x * GAUGE_RADIUS) + '" y="' + f(CY + g.unitLabel.y * GAUGE_RADIUS) + '" ' +
      fontAttrs(g.unitLabel.font, 700) + ' fill="' + c.grey + '" text-anchor="middle" dominant-baseline="central">' + esc(unit.label) + '</text>';
    s += '<text id="speed-label" x="' + f(CX + g.nameLabel.x * GAUGE_RADIUS) + '" y="' + f(CY + g.nameLabel.y * GAUGE_RADIUS) + '" ' +
      fontAttrs(g.nameLabel.font, 700) + ' fill="' + c.text + '" text-anchor="middle" dominant-baseline="central">' + esc(label) + '</text>';
    return s + '</svg>';
  }

  // ---- host-side update ----------------------------------------------------

  function gearText(gear) {
    if (typeof gear === 'string') return gear.length ? gear.slice(0, 2).toUpperCase() : 'N';
    if (typeof gear !== 'number' || !isFinite(gear)) return 'N';
    var g = Math.trunc(gear);
    return g === 0 ? 'N' : (g < 0 ? 'R' : String(g));
  }

  function attrNum(el, name, fallback) {
    var v = el && el.getAttribute ? parseFloat(el.getAttribute(name)) : NaN;
    return isFinite(v) ? v : fallback;
  }

  /**
   * Drives an existing gauge by editing attributes. Missing fields and missing elements are skipped.
   * state: {rpm, gear (0=N, -1=R, 1..10, or 'N'/'R'), speedKmh, shiftLight (boolean)}.
   * Tachometer: rpm moves the needle, speedKmh fills the 3-digit readout (dim zeros + bright digits).
   * Speedometer: speedKmh moves the needle, recomputes #progress-arc, and sets the number.
   * Speed is converted to the gauge's unit (data-unit).
   */
  function update(svgRoot, state) {
    if (!svgRoot || !state) return;
    var q = function (sel) { return svgRoot.querySelector(sel); };
    var kind = svgRoot.getAttribute ? svgRoot.getAttribute('data-kind') : null;
    if (!kind) kind = q('#progress-arc') ? 'speedometer' : 'tachometer';
    var isSpeedo = kind === 'speedometer';
    var dflt = isSpeedo ? DIAL_GEOMETRY : TACH_GEOMETRY;
    var min = attrNum(svgRoot, 'data-min', 0), max = attrNum(svgRoot, 'data-max', 1);
    var s0 = attrNum(svgRoot, 'data-sweep-start', dflt.startDeg), s1 = attrNum(svgRoot, 'data-sweep-end', dflt.endDeg);
    var needle = q('#needle');
    var value, speedInUnit;

    if (state.speedKmh !== undefined) {
      var mph = svgRoot.getAttribute && svgRoot.getAttribute('data-unit') === 'mph';
      var sp = (typeof state.speedKmh === 'number' && isFinite(state.speedKmh)) ? Math.max(0, state.speedKmh) : 0;
      speedInUnit = mph ? sp / KMH_PER_MPH : sp;
    }
    if (isSpeedo) value = speedInUnit;
    else if (state.rpm !== undefined) value = state.rpm;

    if (value !== undefined) {
      var angle = valueToAngle(value, min, max, s0, s1);
      if (needle) needle.setAttribute('transform', rot(angle));
      var pa = q('#progress-arc');
      if (pa) pa.setAttribute('d', arcPath(DIAL_GEOMETRY.progressRadius, s0, angle));
    }

    if (speedInUnit !== undefined) {
      if (isSpeedo) {
        var ro = q('#speed-readout');
        if (ro) ro.textContent = String(splitSpeed(speedInUnit, 4).bright);
      } else {
        var parts = splitSpeed(speedInUnit, TACH_GEOMETRY.digitBox.cells);
        var dimEl = q('#speed-dim'), brightEl = q('#speed-bright');
        if (dimEl) dimEl.textContent = parts.dim;
        if (brightEl) brightEl.textContent = parts.bright;
      }
    }

    var gEl = q('#gear');
    if (gEl && state.gear !== undefined) gEl.textContent = gearText(state.gear);

    var sl = q('#shift-light');
    if (sl && state.shiftLight !== undefined) {
      var on = !!state.shiftLight;
      sl.setAttribute('fill-opacity', on ? '1' : String(TACH_GEOMETRY.shiftLight.offOpacity));
      sl.setAttribute('data-state', on ? 'on' : 'off');
      var glow = q('#shift-light-glow');
      if (glow) glow.setAttribute('fill-opacity', on ? String(TACH_GEOMETRY.shiftLight.glowOpacity) : '0');
    }
  }

  return {
    GAUGE_RADIUS: GAUGE_RADIUS, VIEWBOX: VIEWBOX, CENTER: { x: CX, y: CY }, SKEW_DEG: SKEW_DEG, BASE_PX: BASE_PX,
    KMH_PER_MPH: KMH_PER_MPH, FONT_STACK: FONT_STACK, COLORS: COLORS,
    TACH_GEOMETRY: TACH_GEOMETRY, DIAL_GEOMETRY: DIAL_GEOMETRY,
    valueToAngle: valueToAngle, polar: polar, tickLayout: tickLayout, splitSpeed: splitSpeed,
    needlePolygon: needlePolygon, gearText: gearText,
    buildTachometer: buildTachometer, buildSpeedometer: buildSpeedometer, update: update
  };
});
