/*
 * 立牌模型转换器 PWA — UI glue around the StandeeMaker JS library.
 * Runs entirely in the browser: decode the image on a canvas, run the
 * library, preview the texture, download the .sst or upload it straight to
 * the device's web portal.
 */
(function () {
  'use strict';

  var $ = function (id) { return document.getElementById(id); };
  var DEFAULTS = window.StandeeMaker.defaultOptions();
  var MAX_SRC_SIDE = 1024;
  var STORE_DEVICE = 'standeeMaker.device';
  var PALETTE_IDS = ['skyTop', 'skyMid', 'skyHorizon', 'skyLow',
    'pedestalTop', 'pedestalGold', 'pedestalGoldShade', 'pedestalBody', 'pedestalBase'];

  var srcRgba = null, srcW = 0, srcH = 0;
  var lastResult = null, lastName = '';
  var timer = 0;

  function toast(msg, ok) {
    var el = $('toast');
    el.className = 'toast show ' + (ok ? 'ok' : 'err');
    el.textContent = msg;
    clearTimeout(timer);
    timer = setTimeout(function () { el.className = 'toast'; }, 2800);
  }

  function setStatus(id, msg, cls) {
    var el = $(id);
    el.className = 'status' + (cls ? ' ' + cls : '');
    el.textContent = msg || '';
  }

  function fmtKB(bytes) { return (bytes / 1024).toFixed(1) + ' KB'; }

  function numVal(id, def, lo, hi) {
    var v = parseFloat($(id).value);
    if (!isFinite(v)) return def;
    return Math.min(hi, Math.max(lo, v));
  }

  function sanitizeName(s) {
    s = String(s || '').trim().replace(/[^A-Za-z0-9_-]+/g, '_').replace(/^_+|_+$/g, '');
    if (!s) s = 'standee';
    return s.slice(0, 31);
  }

  function hexToInt(hex) {
    return parseInt(String(hex || '').replace('#', ''), 16) & 0xFFFFFF;
  }

  function gatherOptions() {
    var palette = PALETTE_IDS.map(function (id) { return hexToInt($(id).value); });
    return {
      name: sanitizeName($('name').value),
      size: parseInt($('size').value, 10),
      height: numVal('height', DEFAULTS.height, 0.2, 2.0),
      thickness: numVal('thickness', DEFAULTS.thickness, 0.005, 0.15),
      edgeGrid: Math.round(numVal('edgeGrid', DEFAULTS.edgeGrid, 16, 128)),
      simplify: numVal('simplify', DEFAULTS.simplify, 0.001, 0.1),
      maxRimTris: Math.round(numVal('maxRimTris', DEFAULTS.maxRimTris, 20, 1000)),
      smoothIters: Math.round(numVal('smoothIters', DEFAULTS.smoothIters, 0, 10)),
      edgeColor: hexToInt($('edgeColor').value),
      alphaThreshold: Math.round(numVal('alphaThreshold', DEFAULTS.alphaThreshold, 0, 254)),
      bgMode: $('bgMode').value,
      bgTolerance: Math.round(numVal('bgTolerance', DEFAULTS.bgTolerance, 0, 255)),
      padding: numVal('padding', DEFAULTS.padding, 0.0, 0.25),
      yOffset: numVal('yOffset', DEFAULTS.yOffset, -1, 1),
      mirrorBack: $('mirrorBack').checked,
      palette: palette
    };
  }

  // --- image decoding -------------------------------------------------------

  function loadHtmlImage(file) {
    return new Promise(function (resolve, reject) {
      var url = URL.createObjectURL(file);
      var img = new Image();
      img.onload = function () { URL.revokeObjectURL(url); resolve(img); };
      img.onerror = function () { URL.revokeObjectURL(url); reject(new Error('无法解码该图片格式')); };
      img.src = url;
    });
  }

  function drawScaled(source, w, h) {
    var c = document.createElement('canvas');
    c.width = w;
    c.height = h;
    var g = c.getContext('2d');
    g.imageSmoothingEnabled = true;
    g.imageSmoothingQuality = 'high';
    g.drawImage(source, 0, 0, w, h);
    return c;
  }

  async function decodeFile(file) {
    var bitmap;
    if (window.createImageBitmap) {
      try {
        bitmap = await createImageBitmap(file, { imageOrientation: 'from-image' });
      } catch (e1) {
        try { bitmap = await createImageBitmap(file); }
        catch (e2) { bitmap = await loadHtmlImage(file); }
      }
    } else {
      bitmap = await loadHtmlImage(file);
    }
    var w = bitmap.width || bitmap.naturalWidth;
    var h = bitmap.height || bitmap.naturalHeight;
    if (!w || !h) throw new Error('无法读取图片尺寸');
    // Keep memory bounded on phones: halve until the longer side fits.
    var cur = bitmap, cw = w, ch = h;
    while (cw > MAX_SRC_SIDE || ch > MAX_SRC_SIDE) {
      var nw = Math.max(1, cw >> 1), nh = Math.max(1, ch >> 1);
      cur = drawScaled(cur, nw, nh);
      cw = nw; ch = nh;
    }
    var canvas = drawScaled(cur, cw, ch);
    var ctx = canvas.getContext('2d', { willReadFrequently: true });
    var data = ctx.getImageData(0, 0, cw, ch);
    if (bitmap.close) { try { bitmap.close(); } catch (e) {} }
    return { rgba: data.data, width: cw, height: ch, canvas: canvas };
  }

  function showSourcePreview(canvas) {
    var dst = $('srcCanvas');
    var ctx = dst.getContext('2d');
    ctx.clearRect(0, 0, dst.width, dst.height);
    var scale = Math.min(dst.width / canvas.width, dst.height / canvas.height);
    var w = Math.max(1, Math.round(canvas.width * scale));
    var h = Math.max(1, Math.round(canvas.height * scale));
    ctx.imageSmoothingEnabled = true;
    ctx.imageSmoothingQuality = 'high';
    ctx.drawImage(canvas, Math.round((dst.width - w) / 2), Math.round((dst.height - h) / 2), w, h);
  }

  async function onFileChange() {
    var input = $('imgFile');
    var file = input.files && input.files[0];
    if (!file) return;
    setStatus('info', '正在读取图片…');
    try {
      var dec = await decodeFile(file);
      srcRgba = dec.rgba; srcW = dec.width; srcH = dec.height;
      showSourcePreview(dec.canvas);
      setStatus('info', '已读取图片 ' + srcW + '×' + srcH + '（处理后用于生成，原图若过大将先等比缩小到 ≤' + MAX_SRC_SIDE + ' 像素）。点击“生成 .sst”。');
      invalidateResult();
    } catch (e) {
      srcRgba = null;
      setStatus('info', '读取失败：' + (e && e.message ? e.message : e), 'err');
      toast('读取图片失败', false);
    }
  }

  // --- convert --------------------------------------------------------------

  function invalidateResult() {
    lastResult = null;
    $('downloadBtn').disabled = true;
    $('uploadBtn').disabled = true;
  }

  function showResult(res) {
    var S = res.info.size;
    var out = $('outCanvas');
    out.width = S;
    out.height = S;
    var ctx = out.getContext('2d');
    var img = new ImageData(new Uint8ClampedArray(res.canvas.buffer.slice(0)), S, S);
    ctx.putImageData(img, 0, 0);
  }

  async function generate() {
    if (!srcRgba) {
      toast('请先选择一张图片', false);
      return;
    }
    var opts = gatherOptions();
    $('name').value = opts.name;
    var btn = $('genBtn');
    btn.disabled = true;
    setStatus('info', '正在转换…');
    await new Promise(function (r) { setTimeout(r, 30); });
    try {
      var t0 = (window.performance && performance.now) ? performance.now() : 0;
      var res = window.StandeeMaker.convert(srcRgba, srcW, srcH, opts);
      var ms = t0 ? Math.round(performance.now() - t0) : 0;
      lastResult = res;
      lastName = opts.name;
      showResult(res);
      var i = res.info;
      setStatus('info',
        '已生成：' + i.name + '.sst\n' +
        '纹理 ' + i.size + '×' + i.size + ' ARGB4444（' + fmtKB(i.textureBytes) + '） · 侧壁 ' +
        (i.rimIndices / 6) + ' 条边 / ' + i.rimTris + ' 三角面 · 文件 ' + fmtKB(i.fileBytes) +
        (ms ? ' · 耗时约 ' + ms + ' ms' : ''),
        'ok');
      $('downloadBtn').disabled = false;
      $('uploadBtn').disabled = !canDirectUpload();
      $('uploadStatus').textContent = '';
      toast('转换完成', true);
    } catch (e) {
      invalidateResult();
      setStatus('info', '转换失败：' + (e && e.message ? e.message : e), 'err');
      toast('转换失败', false);
    } finally {
      btn.disabled = false;
    }
  }

  function download() {
    if (!lastResult) return;
    var blob = new Blob([lastResult.sst], { type: 'application/octet-stream' });
    var url = URL.createObjectURL(blob);
    var a = document.createElement('a');
    a.href = url;
    a.download = lastName + '.sst';
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(function () { URL.revokeObjectURL(url); }, 4000);
    toast('已保存 ' + lastName + '.sst', true);
  }

  // --- device upload --------------------------------------------------------

  function canDirectUpload() {
    var proto = location.protocol;
    if (proto === 'https:') return false;  // mixed content blocks HTTP LAN requests
    return true;
  }

  function normalizeBase(v) {
    var s = String(v || '').trim();
    if (!s) s = 'http://192.168.7.1';
    if (!/^https?:\/\//i.test(s)) s = 'http://' + s;
    return s.replace(/\/+$/, '');
  }

  async function apiJson(url, opts) {
    var r = await fetch(url, Object.assign({ cache: 'no-store' }, opts || {}));
    var j = null;
    try { j = await r.json(); } catch (e) {}
    if (!r.ok || !j || j.ok === false) {
      throw new Error((j && j.error) || ('HTTP ' + r.status));
    }
    return j;
  }

  async function pingDevice() {
    var base = normalizeBase($('device').value);
    $('device').value = base;
    localStorage.setItem(STORE_DEVICE, base);
    setStatus('uploadStatus', '正在连接 ' + base + ' …');
    try {
      var s = await apiJson(base + '/api/status');
      setStatus('uploadStatus', '连接成功：模式 ' + (s.mode || '?') + ' · IP ' + (s.ip || '?') +
        (s.provisioned ? ' · 已配网' : ' · 配网热点'), 'ok');
    } catch (e) {
      setStatus('uploadStatus', '连接失败：' + e.message + '（请确认手机已连接设备热点 / 与设备同一局域网）', 'err');
    }
  }

  async function uploadToDevice() {
    if (!lastResult) return;
    if (!canDirectUpload()) {
      setStatus('uploadStatus', '当前页面为 HTTPS，浏览器会拦截向局域网 HTTP 设备的请求，请使用“下载 .sst 文件”后在设备网页上传。', 'err');
      return;
    }
    var base = normalizeBase($('device').value);
    $('device').value = base;
    localStorage.setItem(STORE_DEVICE, base);
    var path = '/standee/' + lastName + '.sst';
    var btn = $('uploadBtn');
    btn.disabled = true;
    setStatus('uploadStatus', '正在上传 ' + path + ' …');
    try {
      var r = await fetch(base + '/api/files/upload?path=' + encodeURIComponent(path), {
        method: 'POST',
        body: lastResult.sst,
        cache: 'no-store'
      });
      var j = null;
      try { j = await r.json(); } catch (e) {}
      if (!r.ok || !j || j.ok === false) throw new Error((j && j.error) || ('HTTP ' + r.status));
      setStatus('uploadStatus', '已上传（' + fmtKB(lastResult.sst.length) + '），正在切换…');
      // The device rescans /standee on its next render frame; retry the
      // selection briefly in case the file is not listed yet.
      var lastErr = null;
      for (var attempt = 0; attempt < 4; attempt++) {
        await new Promise(function (res) { setTimeout(res, attempt === 0 ? 500 : 700); });
        try {
          await apiJson(base + '/api/resources/select', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ kind: 'standee', id: lastName })
          });
          lastErr = null;
          break;
        } catch (e2) {
          lastErr = e2;
        }
      }
      if (lastErr) throw lastErr;
      setStatus('uploadStatus', '已上传并切换立牌：' + lastName, 'ok');
      toast('已上传并切换立牌', true);
    } catch (e) {
      var msg = e && e.message ? e.message : String(e);
      if (e instanceof TypeError) msg = '网络错误（设备不可达 / 跨域被拒绝 / 混合内容被拦截）';
      setStatus('uploadStatus', '上传失败：' + msg, 'err');
    } finally {
      btn.disabled = false;
    }
  }

  // --- wiring ---------------------------------------------------------------

  function init() {
    var saved = localStorage.getItem(STORE_DEVICE);
    if (saved) $('device').value = saved;

    $('imgFile').addEventListener('change', onFileChange);
    $('genBtn').addEventListener('click', generate);
    $('downloadBtn').addEventListener('click', download);
    $('pingBtn').addEventListener('click', pingDevice);
    $('uploadBtn').addEventListener('click', uploadToDevice);
    $('name').addEventListener('change', function () { $('name').value = sanitizeName($('name').value); });

    if (!canDirectUpload()) {
      $('uploadBtn').disabled = true;
      $('uploadHint').textContent = '当前页面通过 HTTPS 打开：浏览器禁止 HTTPS 页面访问局域网 HTTP 设备，请先“下载 .sst 文件”，再在设备网页（http://192.168.7.1）的“模型与文件”页上传。把本应用安装到主屏幕并离线使用时同样适用。';
    } else {
      $('uploadHint').textContent = '上传会覆盖设备上同名的 .sst，并立即切换为该立牌。';
    }

    if ('serviceWorker' in navigator && (location.protocol === 'https:' || location.hostname === 'localhost' || location.hostname === '127.0.0.1')) {
      window.addEventListener('load', function () {
        navigator.serviceWorker.register('./sw.js').catch(function () {});
      });
    }
  }

  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', init);
  else init();
})();
