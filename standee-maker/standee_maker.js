/*
 * StandeeMaker — browser-side port of tools/img2standee.py.
 *
 * Converts an RGBA bitmap into a ShapoGFX standee asset (.sst): white
 * background removal, alpha crop, Lanczos scaling into an S x S ARGB4444
 * texture, Marching Squares silhouette extraction, Laplacian smoothing + RDP
 * retopology, extruded rim mesh and the little-endian .sst container
 * (see main/model/include/standee_format.hpp).
 *
 * The module has no DOM dependency so it runs in the browser (as
 * `window.StandeeMaker`) and in Node (`require(...)`) for tests against the
 * Python reference implementation.
 */
(function (root, factory) {
  'use strict';
  if (typeof module === 'object' && module.exports) module.exports = factory();
  else root.StandeeMaker = factory();
}(typeof self !== 'undefined' ? self : this, function () {
  'use strict';

  var SST_MAGIC = [0x53, 0x53, 0x54, 0x31];  // "SST1"
  var SST_VERSION = 1;
  // Palette order shared with tools/img2standee.py PALETTE_FIELDS and
  // standee_format.hpp PaletteIndex: sky top/mid/horizon/low, pedestal
  // top/gold/gold-shade/body/base.
  var DEFAULT_PALETTE = [
    0x2d4038, 0x526b5c, 0xe6dcc4, 0x3a4a40,
    0xf4ece0, 0xdcb96b, 0xb89248, 0x3e5446, 0x28362d
  ];

  function defaultOptions() {
    return {
      name: 'standee',
      size: 256,            // texture size (power of two, 32..512)
      height: 1.08,         // standee height in world units
      thickness: 0.024,     // extruded rim thickness in world units
      edgeGrid: 64,         // Marching Squares grid resolution
      simplify: 0.008,      // RDP tolerance as a fraction of model width
      maxRimTris: 140,      // tri count target for the extruded rim
      smoothIters: 2,       // Laplacian smoothing passes
      edgeColor: 0xf4ece0,  // rim side wall color (0xRRGGBB)
      alphaThreshold: 48,   // opaque silhouette threshold (0..255)
      bgMode: 'auto',       // 'auto' | 'white' | 'none'
      bgTolerance: 28,      // near-white flood fill tolerance
      padding: 0.03,        // transparent margin fraction inside the texture
      yOffset: 0.0,         // vertical offset above the pedestal deck
      mirrorBack: true,     // mirror UVs on the back face
      palette: DEFAULT_PALETTE.slice()
    };
  }

  function parseRgb(v, def) {
    if (typeof v === 'number' && isFinite(v)) return v & 0xFFFFFF;
    if (typeof v === 'string') {
      var s = v.trim().toLowerCase();
      if (s.indexOf('0x') === 0) s = s.slice(2);
      else if (s.charAt(0) === '#') s = s.slice(1);
      if (/^[0-9a-f]{1,6}$/.test(s)) return parseInt(s, 16) & 0xFFFFFF;
    }
    return def & 0xFFFFFF;
  }

  function isPow2(n) { return n > 0 && (n & (n - 1)) === 0; }
  function pyRound(x) {
    var f = Math.floor(x), d = x - f;
    if (d < 0.5) return f;
    if (d > 0.5) return f + 1;
    return (f % 2 === 0) ? f : f + 1;
  }
  function clamp01(v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

  // ---------------------------------------------------------------------
  // Resampling (matches Pillow's Image.resize filter scaling)
  // ---------------------------------------------------------------------

  function sinc(x) {
    if (x === 0) return 1;
    var px = Math.PI * x;
    return Math.sin(px) / px;
  }

  var KERNELS = {
    bilinear: {
      support: 1.0,
      filter: function (t) {
        t = Math.abs(t);
        return t < 1.0 ? 1.0 - t : 0.0;
      }
    },
    lanczos: {
      support: 3.0,
      filter: function (t) {
        t = Math.abs(t);
        if (t >= 3.0) return 0.0;
        return sinc(t) * sinc(t / 3.0);
      }
    }
  };

  function buildWeights(inSize, outSize, kernel) {
    // `scale` maps output pixel centers to input space; `filterscale` only
    // widens the kernel when reducing (Pillow's ImagingResample does both).
    var scale = inSize / outSize;
    var filterscale = scale < 1.0 ? 1.0 : scale;
    var support = kernel.support * filterscale;
    var invScale = 1.0 / filterscale;
    var list = new Array(outSize);
    for (var xx = 0; xx < outSize; xx++) {
      var center = (xx + 0.5) * scale;
      var xmin = Math.floor(center - support + 0.5);
      if (xmin < 0) xmin = 0;
      var xmax = Math.floor(center + support + 0.5);
      if (xmax > inSize) xmax = inSize;
      var count = xmax - xmin;
      if (count < 0) count = 0;
      var w = new Float64Array(count);
      var ww = 0.0;
      for (var x = 0; x < count; x++) {
        var wt = kernel.filter((x + xmin - center + 0.5) * invScale);
        w[x] = wt;
        ww += wt;
      }
      if (ww !== 0.0) {
        for (x = 0; x < count; x++) w[x] /= ww;
      }
      list[xx] = { start: xmin, count: count, w: w };
    }
    return list;
  }

  function toU8(v) {
    if (v <= 0) return 0;
    if (v >= 255) return 255;
    return Math.floor(v + 0.5);
  }

  // Single channel resample: one horizontal pass into an 8-bit intermediate,
  // then a vertical pass (same pass order as Pillow).
  function resample1(src, sw, sh, dw, dh, kernelName) {
    var kernel = KERNELS[kernelName];
    var wx = buildWeights(sw, dw, kernel);
    var wy = buildWeights(sh, dh, kernel);
    var tmp = new Uint8Array(dw * sh);
    for (var y = 0; y < sh; y++) {
      var rowIn = y * sw, rowOut = y * dw;
      for (var dx = 0; dx < dw; dx++) {
        var kx = wx[dx], acc = 0.0;
        var base = rowIn + kx.start;
        for (var i = 0; i < kx.count; i++) acc += src[base + i] * kx.w[i];
        tmp[rowOut + dx] = toU8(acc);
      }
    }
    var out = new Uint8Array(dw * dh);
    for (var dy = 0; dy < dh; dy++) {
      var ky = wy[dy], rowDst = dy * dw;
      for (var x2 = 0; x2 < dw; x2++) {
        var acc2 = 0.0;
        for (var j = 0; j < ky.count; j++) {
          acc2 += tmp[(ky.start + j) * dw + x2] * ky.w[j];
        }
        out[rowDst + x2] = toU8(acc2);
      }
    }
    return out;
  }

  // RGBA resample. Pillow premultiplies alpha before resampling the bands
  // and divides it out afterwards, so reproduce that to match the reference:
  //   premultiply: p = (c * a + 127) / 255   (8-bit, alpha kept)
  //   unpremultiply: c = min(255, p * 255 / a)   (floor; 0 where a == 0)
  function resample4(src, sw, sh, dw, dh, kernelName) {
    var kernel = KERNELS[kernelName];
    var wx = buildWeights(sw, dw, kernel);
    var wy = buildWeights(sh, dh, kernel);
    var nIn = sw * sh;
    var pre = new Uint8Array(nIn * 4);
    var p;
    for (p = 0; p < nIn; p++) {
      var o0 = p * 4, a0 = src[o0 + 3];
      if (a0 === 0) continue;
      pre[o0] = Math.floor((src[o0] * a0 + 127) / 255);
      pre[o0 + 1] = Math.floor((src[o0 + 1] * a0 + 127) / 255);
      pre[o0 + 2] = Math.floor((src[o0 + 2] * a0 + 127) / 255);
      pre[o0 + 3] = a0;
    }
    var tmp = new Uint8Array(dw * sh * 4);
    var dx, dy, y, i, j;
    for (y = 0; y < sh; y++) {
      for (dx = 0; dx < dw; dx++) {
        var kx = wx[dx], a1 = 0.0, a2 = 0.0, a3 = 0.0, a4 = 0.0;
        var base = (y * sw + kx.start) * 4;
        for (i = 0; i < kx.count; i++) {
          var w = kx.w[i], o = base + i * 4;
          a1 += pre[o] * w;
          a2 += pre[o + 1] * w;
          a3 += pre[o + 2] * w;
          a4 += pre[o + 3] * w;
        }
        var to = (y * dw + dx) * 4;
        tmp[to] = toU8(a1);
        tmp[to + 1] = toU8(a2);
        tmp[to + 2] = toU8(a3);
        tmp[to + 3] = toU8(a4);
      }
    }
    var pm = new Uint8Array(dw * dh * 4);
    for (dy = 0; dy < dh; dy++) {
      var ky = wy[dy];
      for (dx = 0; dx < dw; dx++) {
        var b1 = 0.0, b2 = 0.0, b3 = 0.0, b4 = 0.0;
        for (j = 0; j < ky.count; j++) {
          var w2 = ky.w[j], o2 = ((ky.start + j) * dw + dx) * 4;
          b1 += tmp[o2] * w2;
          b2 += tmp[o2 + 1] * w2;
          b3 += tmp[o2 + 2] * w2;
          b4 += tmp[o2 + 3] * w2;
        }
        var to2 = (dy * dw + dx) * 4;
        pm[to2] = toU8(b1);
        pm[to2 + 1] = toU8(b2);
        pm[to2 + 2] = toU8(b3);
        pm[to2 + 3] = toU8(b4);
      }
    }
    var out = new Uint8Array(dw * dh * 4);
    for (p = 0; p < dw * dh; p++) {
      var o3 = p * 4, a = pm[o3 + 3];
      if (a === 0) continue;
      for (var c = 0; c < 3; c++) {
        var u = Math.floor((pm[o3 + c] * 255) / a);
        out[o3 + c] = u > 255 ? 255 : u;
      }
      out[o3 + 3] = a;
    }
    return out;
  }

  // ---------------------------------------------------------------------
  // Background removal (border flood fill of near-white pixels)
  // ---------------------------------------------------------------------

  function isNearWhite(d, i, tol) {
    return (255 - d[i]) <= tol && (255 - d[i + 1]) <= tol && (255 - d[i + 2]) <= tol;
  }

  function removeWhiteBg(d, w, h, tol) {
    var n = w * h;
    var stack = new Int32Array(n);
    var sp = 0;
    function seed(x, y) {
      var i = (y * w + x) * 4;
      if (d[i + 3] > 0 && isNearWhite(d, i, tol)) {
        d[i + 3] = 0;
        stack[sp++] = y * w + x;
      }
    }
    var x, y;
    for (x = 0; x < w; x++) { seed(x, 0); seed(x, h - 1); }
    for (y = 0; y < h; y++) { seed(0, y); seed(w - 1, y); }
    while (sp > 0) {
      var p = stack[--sp];
      x = p % w;
      y = (p / w) | 0;
      if (x > 0) {
        var i1 = (p - 1) * 4;
        if (d[i1 + 3] > 0 && isNearWhite(d, i1, tol)) { d[i1 + 3] = 0; stack[sp++] = p - 1; }
      }
      if (x < w - 1) {
        var i2 = (p + 1) * 4;
        if (d[i2 + 3] > 0 && isNearWhite(d, i2, tol)) { d[i2 + 3] = 0; stack[sp++] = p + 1; }
      }
      if (y > 0) {
        var i3 = (p - w) * 4;
        if (d[i3 + 3] > 0 && isNearWhite(d, i3, tol)) { d[i3 + 3] = 0; stack[sp++] = p - w; }
      }
      if (y < h - 1) {
        var i4 = (p + w) * 4;
        if (d[i4 + 3] > 0 && isNearWhite(d, i4, tol)) { d[i4 + 3] = 0; stack[sp++] = p + w; }
      }
    }
  }

  function hasMeaningfulAlpha(d, n) {
    for (var i = 3; i < n; i += 4) {
      if (d[i] < 245) return true;
    }
    return false;
  }

  function packArgb4444(r, g, b, a) {
    var a4 = a < 255 ? Math.floor((a + 8) / 17) : 15;
    if (a4 > 15) a4 = 15;
    if (a4 === 0) return 0;
    var r4 = Math.floor((r + 8) / 17); if (r4 > 15) r4 = 15;
    var g4 = Math.floor((g + 8) / 17); if (g4 > 15) g4 = 15;
    var b4 = Math.floor((b + 8) / 17); if (b4 > 15) b4 = 15;
    return ((a4 << 12) | (r4 << 8) | (g4 << 4) | b4) & 0xFFFF;
  }

  // ---------------------------------------------------------------------
  // Marching Squares contour extraction
  // ---------------------------------------------------------------------

  var MS_TABLE = {
    1: [[3, 0]], 2: [[0, 1]], 3: [[3, 1]], 4: [[1, 2]],
    5: [[3, 2], [1, 0]], 6: [[0, 2]], 7: [[3, 2]], 8: [[2, 3]],
    9: [[2, 0]], 10: [[0, 3], [2, 1]], 11: [[2, 1]], 12: [[1, 3]],
    13: [[1, 0]], 14: [[0, 3]]
  };

  function marchingSquaresSegments(alpha, sSide, gridN, iso) {
    var small = resample1(alpha, sSide, sSide, gridN, gridN, 'bilinear');
    var W = gridN + 2, H = gridN + 2;
    var field = new Float64Array(W * H);
    var x, y;
    for (y = 0; y < gridN; y++) {
      for (x = 0; x < gridN; x++) field[(y + 1) * W + (x + 1)] = small[y * gridN + x];
    }
    function interp(v0, v1) {
      var dv = v1 - v0;
      if (Math.abs(dv) < 1e-6) return 0.5;
      return clamp01((iso - v0) / dv);
    }
    function toNorm(cx, cy) {
      return [clamp01((cx - 0.5) / gridN), clamp01((cy - 0.5) / gridN)];
    }
    var segs = [];
    for (y = 0; y < H - 1; y++) {
      for (x = 0; x < W - 1; x++) {
        var tl = field[y * W + x], tr = field[y * W + x + 1];
        var br = field[(y + 1) * W + x + 1], bl = field[(y + 1) * W + x];
        var cs = (tl >= iso ? 1 : 0) | (tr >= iso ? 2 : 0) |
                 (br >= iso ? 4 : 0) | (bl >= iso ? 8 : 0);
        if (cs === 0 || cs === 15) continue;
        var pts = [
          [x + interp(tl, tr), y],
          [x + 1, y + interp(tr, br)],
          [x + 1 - interp(br, bl), y + 1],
          [x, y + 1 - interp(bl, tl)]
        ];
        var pairs = MS_TABLE[cs];
        for (var k = 0; k < pairs.length; k++) {
          var p0 = toNorm(pts[pairs[k][0]][0], pts[pairs[k][0]][1]);
          var p1 = toNorm(pts[pairs[k][1]][0], pts[pairs[k][1]][1]);
          var dx = p0[0] - p1[0], dy = p0[1] - p1[1];
          if (dx * dx + dy * dy > 1e-10) segs.push([p0, p1]);
        }
      }
    }
    return segs;
  }

  function chainLoops(segs) {
    function key(pt) {
      return Math.round(pt[0] * 10000) + ',' + Math.round(pt[1] * 10000);
    }
    var adj = {};
    var i;
    for (i = 0; i < segs.length; i++) {
      var k0 = key(segs[i][0]);
      if (!adj[k0]) adj[k0] = [];
      adj[k0].push(i);
    }
    var used = new Uint8Array(segs.length);
    var loops = [];
    for (var start = 0; start < segs.length; start++) {
      if (used[start]) continue;
      used[start] = 1;
      var loop = [segs[start][0], segs[start][1]];
      var cur = segs[start][1];
      var startK = key(segs[start][0]);
      for (var step = 0; step < segs.length + 4; step++) {
        var ck = key(cur);
        if (ck === startK) break;
        var cands = adj[ck];
        var nxt = -1;
        if (cands) {
          for (var c = 0; c < cands.length; c++) {
            if (!used[cands[c]]) { nxt = cands[c]; break; }
          }
        }
        if (nxt < 0) break;
        used[nxt] = 1;
        cur = segs[nxt][1];
        loop.push(cur);
      }
      if (loop.length >= 4) {
        if (key(loop[loop.length - 1]) === key(loop[0])) loop.pop();
        loops.push(loop);
      }
    }
    return loops;
  }

  function polygonSignedArea(pts) {
    var s = 0;
    var n = pts.length;
    for (var i = 0; i < n; i++) {
      var a = pts[i], b = pts[(i + 1) % n];
      s += a[0] * b[1] - b[0] * a[1];
    }
    return 0.5 * s;
  }

  function pointLineDist(p, a, b) {
    var dx = b[0] - a[0], dy = b[1] - a[1];
    var l2 = dx * dx + dy * dy;
    if (l2 < 1e-12) return Math.hypot(p[0] - a[0], p[1] - a[1]);
    var t = ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / l2;
    return Math.hypot(p[0] - (a[0] + t * dx), p[1] - (a[1] + t * dy));
  }

  function rdpOpen(pts, eps) {
    if (pts.length <= 2) return pts;
    var maxD = -1, idx = 0;
    var a = pts[0], b = pts[pts.length - 1];
    for (var i = 1; i < pts.length - 1; i++) {
      var d = pointLineDist(pts[i], a, b);
      if (d > maxD) { maxD = d; idx = i; }
    }
    if (maxD > eps) {
      var left = rdpOpen(pts.slice(0, idx + 1), eps);
      var right = rdpOpen(pts.slice(idx), eps);
      return left.slice(0, -1).concat(right);
    }
    return [a, b];
  }

  function simplifyClosedLoop(pts, eps, maxVerts) {
    function runOnce(tol) {
      var n = pts.length;
      if (n <= 4) return pts.slice();
      var i0 = 0, bestD = -1, i1 = Math.floor(n / 2);
      for (var i = 1; i < n; i++) {
        var dx = pts[i][0] - pts[i0][0], dy = pts[i][1] - pts[i0][1];
        var d = dx * dx + dy * dy;
        if (d > bestD) { bestD = d; i1 = i; }
      }
      var part1 = rdpOpen(pts.slice(i0, i1 + 1), tol);
      var part2 = rdpOpen(pts.slice(i1).concat([pts[i0]]), tol);
      var out = part1.slice(0, -1).concat(part2.slice(0, -1));
      return out.length >= 3 ? out : pts.slice(0, 3);
    }
    var curEps = eps;
    var res = runOnce(curEps);
    for (var k = 0; k < 16; k++) {
      if (res.length <= maxVerts) break;
      curEps *= 1.32;
      res = runOnce(curEps);
    }
    return res;
  }

  function smoothLaplacian(pts, iters, alpha) {
    var cur = pts.map(function (p) { return [p[0], p[1]]; });
    var n = cur.length;
    if (n < 6) return cur;
    for (var it = 0; it < iters; it++) {
      var nxt = new Array(n);
      for (var i = 0; i < n; i++) {
        var prev = cur[(i - 1 + n) % n], c = cur[i], next = cur[(i + 1) % n];
        var mx = 0.5 * (prev[0] + next[0]), my = 0.5 * (prev[1] + next[1]);
        nxt[i] = [c[0] + (mx - c[0]) * alpha, c[1] + (my - c[1]) * alpha];
      }
      cur = nxt;
    }
    return cur;
  }

  // ---------------------------------------------------------------------
  // Rim mesh: silhouette contour extruded from -t/2 to +t/2
  // ---------------------------------------------------------------------

  function buildSmoothRim(alpha, sSide, opts) {
    var segs = marchingSquaresSegments(alpha, sSide, opts.edgeGrid, opts.alphaThreshold);
    var loops = chainLoops(segs);
    if (!loops.length) return { verts: [], indices: [], rawPts: 0 };

    loops.sort(function (a, b) {
      return Math.abs(polygonSignedArea(b)) - Math.abs(polygonSignedArea(a));
    });
    var main = loops[0];
    var widthWorld = opts.height, heightWorld = opts.height;
    var worldRaw = main.map(function (p) {
      return [(p[0] - 0.5) * widthWorld, opts.yOffset + (1.0 - p[1]) * heightWorld];
    });
    if (polygonSignedArea(worldRaw) < 0) worldRaw.reverse();

    var worldSmooth = smoothLaplacian(worldRaw, opts.smoothIters, 0.30);
    var maxVerts = Math.max(12, Math.floor(opts.maxRimTris / 2));
    var poly = simplifyClosedLoop(worldSmooth, opts.simplify * widthWorld, maxVerts);
    var n = poly.length;

    var edgeN = new Array(n);
    for (var i = 0; i < n; i++) {
      var x0 = poly[i][0], y0 = poly[i][1];
      var x1 = poly[(i + 1) % n][0], y1 = poly[(i + 1) % n][1];
      var dx = x1 - x0, dy = y1 - y0;
      var ln = Math.hypot(dx, dy);
      edgeN[i] = ln < 1e-8 ? [0, 1] : [dy / ln, -dx / ln];
    }

    var zf = opts.thickness * 0.5, zb = -opts.thickness * 0.5;
    var verts = [], indices = [];
    function blendN(na, nb) {
      var dot = na[0] * nb[0] + na[1] * nb[1];
      if (dot < 0.55) return na;
      var sx = na[0] + nb[0], sy = na[1] + nb[1];
      var sl = Math.hypot(sx, sy);
      return sl > 1e-8 ? [sx / sl, sy / sl] : na;
    }
    for (i = 0; i < n; i++) {
      x0 = poly[i][0]; y0 = poly[i][1];
      x1 = poly[(i + 1) % n][0]; y1 = poly[(i + 1) % n][1];
      var ncur = edgeN[i], nprev = edgeN[(i - 1 + n) % n], nnext = edgeN[(i + 1) % n];
      var n0 = blendN(ncur, nprev), n1 = blendN(ncur, nnext);
      var base = verts.length;
      verts.push([x0, y0, zb, n0[0], n0[1], 0]);
      verts.push([x1, y1, zb, n1[0], n1[1], 0]);
      verts.push([x1, y1, zf, n1[0], n1[1], 0]);
      verts.push([x0, y0, zf, n0[0], n0[1], 0]);
      indices.push(base, base + 1, base + 2, base, base + 2, base + 3);
    }
    return { verts: verts, indices: indices, rawPts: worldRaw.length };
  }

  // ---------------------------------------------------------------------
  // .sst container (little endian, see standee_format.hpp)
  // ---------------------------------------------------------------------

  function encodeDisplayName(name) {
    var text = String(name == null ? '' : name);
    var enc = typeof TextEncoder !== 'undefined'
      ? new TextEncoder().encode(text)
      : Uint8Array.from(Buffer.from(text, 'utf8'));
    var out = new Uint8Array(32);
    var n = Math.min(31, enc.length);
    while (n > 0 && (enc[n - 1] & 0xC0) === 0x80) n--;
    out.set(enc.subarray(0, n));
    return out;
  }

  function writeSst(asset, opts) {
    var S = asset.size;
    var verts = asset.verts, indices = asset.indices;
    var vertCount = verts.length, indexCount = indices.length;
    var total = 104 + S * S * 2 + vertCount * 36 + indexCount * 2;
    var buf = new ArrayBuffer(total);
    var dv = new DataView(buf);
    var u8 = new Uint8Array(buf);
    var off = 0;
    var i;
    for (i = 0; i < 4; i++) u8[i] = SST_MAGIC[i];
    dv.setUint16(4, SST_VERSION, true);
    dv.setUint16(6, opts.mirrorBack ? 1 : 0, true);
    dv.setUint16(8, S, true);
    dv.setUint16(10, S, true);
    dv.setFloat32(12, opts.height, true);
    dv.setFloat32(16, opts.height, true);
    dv.setFloat32(20, opts.thickness, true);
    dv.setFloat32(24, opts.yOffset, true);
    var edge = 0xFF000000 | (opts.edgeColor & 0xFFFFFF);
    dv.setUint32(28, edge, true);
    for (i = 0; i < 9; i++) dv.setUint32(32 + i * 4, (0xFF000000 | (opts.palette[i] & 0xFFFFFF)) >>> 0, true);
    dv.setUint16(68, vertCount, true);
    dv.setUint16(70, indexCount, true);
    var nameBytes = encodeDisplayName(opts.name);
    for (i = 0; i < 32; i++) u8[72 + i] = nameBytes[i];
    off = 104;
    var texWords = asset.texWords;
    for (i = 0; i < texWords.length; i++, off += 2) dv.setUint16(off, texWords[i], true);
    for (i = 0; i < vertCount; i++) {
      var v = verts[i];
      dv.setFloat32(off, v[0], true); off += 4;
      dv.setFloat32(off, v[1], true); off += 4;
      dv.setFloat32(off, v[2], true); off += 4;
      dv.setFloat32(off, v[3], true); off += 4;
      dv.setFloat32(off, v[4], true); off += 4;
      dv.setFloat32(off, v[5], true); off += 4;
      dv.setFloat32(off, 0.0, true); off += 4;
      dv.setFloat32(off, 0.0, true); off += 4;
      dv.setUint32(off, edge, true); off += 4;
    }
    for (i = 0; i < indexCount; i++, off += 2) dv.setUint16(off, indices[i], true);
    return u8;
  }

  // ---------------------------------------------------------------------
  // Public entry point
  // ---------------------------------------------------------------------

  // rgba: RGBA bytes (Uint8Array / Uint8ClampedArray / Array), row-major,
  // top-down; w, h: its size. Returns { sst, canvas, alpha, info }.
  function convert(rgba, w, h, userOptions) {
    var opts = defaultOptions();
    if (userOptions) {
      for (var k in userOptions) {
        if (Object.prototype.hasOwnProperty.call(userOptions, k) &&
            userOptions[k] !== undefined && userOptions[k] !== null) {
          opts[k] = userOptions[k];
        }
      }
    }
    var S = opts.size | 0;
    if (!isPow2(S) || S < 32 || S > 512) {
      throw new Error('texture size must be a power of two from 32 to 512');
    }
    opts.size = S;
    opts.edgeColor = parseRgb(opts.edgeColor, 0xf4ece0);
    var palette = new Array(9);
    for (var pi = 0; pi < 9; pi++) {
      var pv = opts.palette && opts.palette[pi] !== undefined ? opts.palette[pi] : DEFAULT_PALETTE[pi];
      palette[pi] = parseRgb(pv, DEFAULT_PALETTE[pi]);
    }
    opts.palette = palette;

    if (!rgba || w <= 0 || h <= 0 || rgba.length < w * h * 4) {
      throw new Error('invalid image pixels');
    }
    var data = new Uint8Array(rgba.length);
    data.set(rgba);

    if (opts.bgMode === 'white') {
      removeWhiteBg(data, w, h, opts.bgTolerance);
    } else if (opts.bgMode === 'auto' && !hasMeaningfulAlpha(data, w * h * 4)) {
      removeWhiteBg(data, w, h, opts.bgTolerance);
    }

    // Opaque silhouette bbox (alpha >= threshold), like alpha.getbbox().
    var minX = w, minY = h, maxX = -1, maxY = -1;
    var x, y, i;
    for (y = 0; y < h; y++) {
      for (x = 0; x < w; x++) {
        if (data[(y * w + x) * 4 + 3] >= opts.alphaThreshold) {
          if (x < minX) minX = x;
          if (x > maxX) maxX = x;
          if (y < minY) minY = y;
          if (y > maxY) maxY = y;
        }
      }
    }
    if (maxX < 0) throw new Error('image is fully transparent after background removal');
    var cw = maxX - minX + 1, ch = maxY - minY + 1;
    var cropped = new Uint8Array(cw * ch * 4);
    for (y = 0; y < ch; y++) {
      var srcRow = ((minY + y) * w + minX) * 4;
      cropped.set(data.subarray(srcRow, srcRow + cw * 4), y * cw * 4);
    }

    var padPx = Math.max(2, pyRound(S * opts.padding));
    var avail = S - 2 * padPx;
    var scale = Math.min(avail / cw, avail / ch);
    var nw = Math.max(1, pyRound(cw * scale));
    var nh = Math.max(1, pyRound(ch * scale));
    var resized = resample4(cropped, cw, ch, nw, nh, 'lanczos');

    // Paste onto a transparent S x S canvas with the resized image's alpha as
    // the mask; this reproduces Pillow's paste (out = src * a / 255, alpha =
    // a * a / 255) so the output matches tools/img2standee.py.
    var canvas = new Uint8Array(S * S * 4);
    var pasteX = (S - nw) >> 1;
    var pasteY = S - padPx - nh;
    for (y = 0; y < nh; y++) {
      for (x = 0; x < nw; x++) {
        var si = (y * nw + x) * 4;
        var a = resized[si + 3];
        if (a === 0) continue;
        var di = ((pasteY + y) * S + pasteX + x) * 4;
        canvas[di] = Math.floor((resized[si] * a + 127) / 255);
        canvas[di + 1] = Math.floor((resized[si + 1] * a + 127) / 255);
        canvas[di + 2] = Math.floor((resized[si + 2] * a + 127) / 255);
        canvas[di + 3] = Math.floor((a * a + 127) / 255);
      }
    }

    var texWords = new Uint16Array(S * S);
    var alpha = new Uint8Array(S * S);
    for (i = 0; i < S * S; i++) {
      var o = i * 4;
      texWords[i] = packArgb4444(canvas[o], canvas[o + 1], canvas[o + 2], canvas[o + 3]);
      alpha[i] = canvas[o + 3];
    }

    var rim = buildSmoothRim(alpha, S, opts);
    if (rim.verts.length > 4096 || rim.indices.length > 16384) {
      throw new Error('contour too complex for the device limits');
    }
    var asset = {
      size: S, texWords: texWords, verts: rim.verts, indices: rim.indices
    };
    var sst = writeSst(asset, opts);
    return {
      sst: sst,
      canvas: canvas,
      alpha: alpha,
      info: {
        name: opts.name,
        size: S,
        textureBytes: S * S * 2,
        rimVerts: rim.verts.length,
        rimIndices: rim.indices.length,
        rimTris: rim.indices.length / 3,
        rawContourPoints: rim.rawPts,
        width: opts.height,
        height: opts.height,
        thickness: opts.thickness,
        yOffset: opts.yOffset,
        mirrorBack: !!opts.mirrorBack,
        edgeColor: opts.edgeColor,
        palette: opts.palette,
        fileBytes: sst.length
      }
    };
  }

  return {
    convert: convert,
    defaultOptions: defaultOptions,
    // Exposed for unit tests against the Python implementation.
    _internal: {
      resample1: resample1,
      resample4: resample4,
      smoothLaplacian: smoothLaplacian,
      simplifyClosedLoop: simplifyClosedLoop,
      polygonSignedArea: polygonSignedArea,
      packArgb4444: packArgb4444
    }
  };
}));
