# Manual transmission gauges

Two SVG gauges for a driving-mod HUD. UI only: no game data.

- **Tachometer (style A):** a big open analogue arc (240 deg, open at the bottom right), a magenta redline arc, a tapered white needle, the gear in a thin circle, and a big italic 3-digit speed with dim leading zeros and a unit label.
- **Speedometer (style B):** a near-full round dial (270 deg) with fine ticks, a magenta progress arc, a thin needle, and a big italic number in a centre circle with the unit and "SPEED" underneath.

## Files

| File | Purpose |
|---|---|
| `gauges.js` | Dependency-free module (CommonJS, or `window.Gauges` as a plain script): builders, `update`, geometry constants, pure helpers. |
| `tachometer.svg`, `speedometer.svg` | Output of the builders with default options (0-9000 rpm, redline 7500, km/h; 0-320 km/h). |
| `build.mjs` | `node build.mjs` regenerates both SVGs. |
| `tests.mjs` | `node tests.mjs`. Also checks that the committed SVGs equal the builder output. |
| `preview.html` | Open in a browser; both gauges on a navy panel (700 px wide) with a fake drive and a unit switch. No network. |

## Builder options

Both builders take one options object.

| Option | Default | Meaning |
|---|---|---|
| `accent` | `#ff2d87` | magenta: redline, progress arc, shift light |
| `face`, `faceOpacity` | `#1a1f2e`, `0.9` | face disc (`faceOpacity: 0` is transparent) |
| `grey` | `#5a5f6a` | arcs, ticks, unit text |
| `dim` (tach) | `#5a5f6a` | dim leading zeros |
| `text` | `#f2f2f2` | numbers, gear circle |
| `needleColor` | `text` | needle fill; feed it from the `needle_color` setting. `needle_color` is accepted as an alias |
| `size`, `scale` | `256`, `1` | pixel `width`/`height` = `size * scale`; feed `scale` from `gauge_scale`. `gaugeScale` is an alias. Non-positive or non-finite scale is ignored. The view box never changes |
| `unit` | `km/h` | `km/h` or `mph`; the digital speed (tach) or the dial scale (speedo) |

Tachometer only: `maxRpm` 9000, `redline` 7500, `majorStep` 1000, `minorStep` 500, `labelDivisor` 1000 (numbers 0..9).
Speedometer only: `maxSpeed` (320 km/h, 200 mph), `majorStep` (40, 20), `minorStep` (20, 10), `label` ("SPEED").

## Ids

Tachometer: `tachometer` (root), `face`, `arc`, `redzone`, `ticks-major`, `ticks-minor`, `labels`, `shift-light`, `shift-light-glow`, `needle`, `gear-indicator`, `gear-circle`, `gear`, `speed-unit`, `speed-readout` (a `<text>` holding `speed-dim` and `speed-bright` tspans).

Speedometer: `speedometer` (root), `face`, `track-arc`, `progress-arc`, `ticks-major`, `ticks-minor`, `labels`, `needle`, `center-circle`, `speed-readout`, `speed-unit`, `speed-label`.

The root `<svg>` carries `data-kind`, `data-min`, `data-max`, `data-sweep-start`, `data-sweep-end`, `data-unit` (and `data-redline` on the tach), so `update()` needs no other configuration.

## Driving it from a host

```js
Gauges.update(tachRoot,  { rpm: 6200, gear: 3, speedKmh: 141, shiftLight: false });
Gauges.update(speedRoot, { speedKmh: 141 });
```

- Needle: `transform` on `#needle` is `rotate(<deg> 110 110)`.
- Tach readout: `#speed-dim` gets the leading zeros, `#speed-bright` the digits (`67` -> `0` + `67`, `5` -> `00` + `5`, `0` -> `00` + `0`). Speed is rounded, clamped to 0..999, and NaN becomes 0. `Gauges.splitSpeed` does this split.
- Speedometer: `update` also rewrites `#progress-arc` `d` from the start angle to the needle angle. A zero-length arc is a bare `M x y` (draws nothing).
- Gear: `0` = N, `-1` = R, `1`-`10`, or a string.
- Shift light: dot `fill-opacity` `0.18` (off) or `1` (on), glow `0` or `0.35`; `data-state` is set too.
- Speed is `speedKmh`; `update` converts to mph when `data-unit="mph"`.

## Angle mapping

`valueToAngle(value, min, max, sweepStart, sweepEnd)` is linear and clamped. A non-finite or non-number value, or `max <= min`, returns `sweepStart`.

0 deg points straight up; positive is clockwise (SVG `rotate()`); Y points down.

| Gauge | start | sweep | end | notes |
|---|---|---|---|---|
| Tachometer | -150 | 240 | +90 | 0 at lower left, top at -30 (4.5k of 9k), max at 3 o'clock |
| Speedometer | -135 | 270 | +135 | the gap is at the bottom |

## Geometry for a native port (ImGui draw list)

Everything is a fraction of the gauge radius `R`. In the SVG `R = 100` view-box units (`GAUGE_RADIUS`), the view box is 220 x 220 and the centre is (110,110). A native port picks a pixel radius `pr` and centre `C`, and multiplies every fraction below by `pr`. The exact numbers are exported as `TACH_GEOMETRY` and `DIAL_GEOMETRY` (frozen objects), plus `COLORS`, `FONT_STACK`, `SKEW_DEG` and `GAUGE_RADIUS`.

`polar(C, r, a)`: `x = C.x + r*sin(a)`, `y = C.y - r*cos(a)`. ImGui `PathArcTo` angle: `imgui_rad = (deg - 90) * pi / 180`. The SVG arcs are strokes centred on the radius.

### Tachometer (`TACH_GEOMETRY`)

| Part | Constant | Value (x R) |
|---|---|---|
| Arc | `startDeg`, `sweepDeg`, `endDeg` | -150, 240, +90 (deg) |
| Grey arc, from start to the redline angle | `arcRadius`, `arcStroke` | 0.95, 0.03 |
| Magenta arc, redline angle to end | `arcRadius`, `redlineStroke` | 0.95, 0.055 |
| Ticks | `tickOuter` -> `tickMajorInner` / `tickMinorInner` | 0.90 -> 0.82 / 0.86 |
| Tick widths | `tickMajorWidth`, `tickMinorWidth` | 0.012, 0.006 |
| Numbers (rpm/1000, centred on the point; numbers at or above the redline are magenta) | `labelRadius`, `labelFont` | 0.74, 0.12 (font size) |
| Needle: tapered quad, drawn up then rotated about the centre | `needleInner`, `needleOuter` | 0.57, 0.97 |
| Needle half widths at inner / outer end | `needleHalfWidthInner`, `needleHalfWidthOuter` | 0.006, 0.022 |
| Gear circle (thin white ring, no fill) | `gearCircleRadius`, `gearCircleStroke` | 0.23, 0.014 |
| Gear text, centred at the centre, bold italic | `gearFont` | 0.36 |
| Digit box: centre offset, width, cell count, font size | `digitBox.cx`, `.cy`, `.width`, `.cells`, `.font` | +0.30, +0.63, 1.10, 3, 0.85 |
| Unit label, right aligned at an offset | `unitLabel.x`, `.y`, `.font` | +0.95, +0.20, 0.20 |
| Shift light dot / glow | `shiftLight.x`, `.y`, `.radius`, `.glowRadius` | 0, -0.45, 0.045, 0.10 |
| Shift light opacity off / glow on | `offOpacity`, `glowOpacity` | 0.18, 0.35 |
| Face disc | `faceRadius` | 1.04 |

The digit box is three equal cells of `width / 3`. Each digit is centred in its cell, so the readout does not jitter; dim digits (`COLORS.dim`) are the leading cells, bright digits (`COLORS.white`) fill from the right. Offsets are measured from the gauge centre (+x right, +y down).

### Speedometer (`DIAL_GEOMETRY`)

| Part | Constant | Value (x R) |
|---|---|---|
| Arc | `startDeg`, `sweepDeg`, `endDeg` | -135, 270, +135 (deg) |
| Magenta progress arc, start to the value | `progressRadius`, `progressStroke` | 0.94, 0.045 |
| Dim full-sweep track under it | `trackStroke` | 0.012 |
| Ticks | `tickOuter` -> `tickMajorInner` / `tickMinorInner` | 0.86 -> 0.78 / 0.82 |
| Tick widths | `tickMajorWidth`, `tickMinorWidth` | 0.010, 0.005 |
| Numbers | `labelRadius`, `labelFont` | 0.67, 0.105 |
| Needle (tapered quad) | `needleInner`, `needleOuter` | 0.44, 0.90 |
| Needle half widths | `needleHalfWidthInner`, `needleHalfWidthOuter` | 0.006, 0.010 |
| Centre circle | `centerCircleRadius`, `centerCircleStroke` | 0.44, 0.016 |
| Number in the circle (bold italic, centred) | `numberFont`, `numberY` | 0.42, 0 |
| Unit label (centred, grey) | `unitLabel.x`, `.y`, `.font` | 0, +0.66, 0.11 |
| Name label "SPEED" (centred, white) | `nameLabel.x`, `.y`, `.font` | 0, +0.89, 0.13 |

`needlePolygon(geometry)` returns the four needle corners (view-box units, pointing up); rotate them about the centre by `valueToAngle(...)`.

### Italic text

SVG draws italic text with `skewX(-12)` (`SKEW_DEG`) about the text's own anchor, so the baseline stays fixed and the top leans right. In ImGui there is no italic font: draw each glyph quad with `x += tan(12 deg) * (baselineY - y)` applied to its vertices. Text is bold; the font stack is `'Bahnschrift','DIN Condensed','Arial Narrow',sans-serif`. The numbers around the scales are upright; gear, speed, unit and the dial number are skewed.

## Notes on the reference

- The scale numbers in the reference sit inside the arc, not outside it; the port follows the reference (`labelRadius` 0.74).
- Fonts depend on what is installed. `Bahnschrift` ships with Windows 10/11; elsewhere the stack falls back to a narrow sans. The big readout uses `textLength` so its width stays fixed whichever font is used.
