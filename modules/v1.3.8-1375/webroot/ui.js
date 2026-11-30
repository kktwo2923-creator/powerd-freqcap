/* ────────────────────── 管理器桥（pdExec / pdApi 适配）（原 bridge.js） ────────────────────── */
/* 管理器适配层：统一各管理器的 root 执行接口，暴露 pdExec(cmd)。
 * 依次尝试 kernelsu.exec(Promise) → ksu.exec(回调) → $mmrl.exec → magisk.exec。
 * 旧版 restore.js / version.js 硬编码 window.ksu.exec，在 MMRL / Magisk 壳下失效。
 */
(function () {
  'use strict';

  var TIMEOUT_MS = 20000;

  /* 路径 A：新版接口，返回 Promise */
  function viaPromiseApi(api) {
    return function (cmd) {
      return Promise.resolve(api.exec(cmd)).then(function (r) {
        if (typeof r === 'string') return r;
        if (r && typeof r.stdout === 'string') return r.stdout;
        return String(r == null ? '' : r);
      });
    };
  }

  /* 路径 B：老式回调接口 window[name] = function(errno, stdout, stderr) */
  function viaCallbackApi(api) {
    return function (cmd) {
      return new Promise(function (resolve, reject) {
        var name = 'pd_cb_' + Date.now() + '_' + Math.floor(Math.random() * 1e6);
        var timer = setTimeout(function () {
          try { delete window[name]; } catch (e) {}
          reject(new Error('执行超时（' + (TIMEOUT_MS / 1000) + 's）'));
        }, TIMEOUT_MS);
        window[name] = function (errno, stdout, stderr) {
          clearTimeout(timer);
          try { delete window[name]; } catch (e) {}
          var out = String(stdout == null ? '' : stdout);
          // 后端把 ERR: 写在 stdout，这里保持原样交给调用方判断
          if (out) { resolve(out); return; }
          if (Number(errno) !== 0) {
            reject(new Error(String(stderr || ('errno ' + errno)).trim()));
            return;
          }
          resolve('');
        };
        try {
          api.exec(cmd, '{}', name);
        } catch (e) {
          clearTimeout(timer);
          try { delete window[name]; } catch (e2) {}
          reject(e);
        }
      });
    };
  }

  function detect() {
    // 1. KernelSU Next / MMRL：Promise 风格
    if (window.kernelsu && typeof window.kernelsu.exec === 'function') {
      return { run: viaPromiseApi(window.kernelsu), name: 'kernelsu' };
    }
    // 2. KernelSU / APatch：回调风格
    if (window.ksu && typeof window.ksu.exec === 'function') {
      return { run: viaCallbackApi(window.ksu), name: 'ksu' };
    }
    // 3. MMRL 注入的 $mmrl（Magisk / KSU 通吃的第三方壳）
    if (window.$mmrl && typeof window.$mmrl.exec === 'function') {
      return { run: viaPromiseApi(window.$mmrl), name: 'mmrl' };
    }
    // 4. 部分 Magisk WebUI 兼容壳提供 window.magisk.exec
    if (window.magisk && typeof window.magisk.exec === 'function') {
      return { run: viaPromiseApi(window.magisk), name: 'magisk' };
    }
    return null;
  }

  var impl = null;
  function pdExec(cmd) {
    if (!impl) impl = detect();
    if (!impl) {
      var e = new Error('当前管理器没有提供 WebUI 执行接口（需要 KernelSU / APatch / MMRL）');
      e.code = 'NO_API';
      return Promise.reject(e);
    }
    return impl.run(cmd);
  }

  function pdHasApi() { if (!impl) impl = detect(); return !!impl; }
  function pdApiName() { if (!impl) impl = detect(); return impl ? impl.name : 'none'; }

  /* 供调试：在控制台执行 __pdApi() 查看当前走的是哪条通道 */
  window.__pdApi = function () { return { api: pdApiName(), has: pdHasApi() }; };
  window.pdExec = pdExec;
  window.pdHasApi = pdHasApi;
  window.pdApiName = pdApiName;
})();

/* ────────────────────── 全屏注入外壳（ui.js v7） ──────────────────────
 * 底部药丸 tabbar（首页 / 功能 / 监控 / 关于）+ 9 个二级页 + 三级页
 * 数据全部经 api.sh（复用上面的 pdExec 桥）；配置键严格对齐 SPEC §2
 * 纯 ES5、无构建；#pd-shell 只建一次；监控页 2 秒轮询、离开即停
 */
(function () {
  'use strict';

  var MOD = '';                    // 模块目录
  var CONF = {}, TIMES = {}, LOCKS = {};   // 值 / 读时间 / 提交时间
  var CTL = {}, GRP = {}, BUILT = {}, DEF = {};   // 控件 / 条件组 / 已建页 / 表单定义
  var ENGINE = 'bin', CUR = '';
  var MON = null, MONERR = '', ST = null;        // monitor / status 数据
  var ABOUT = {}, VER = '', LOGTEXT = '', LOGF = 'all';
  var SPK = { kind: 'media' }, SPKLIST = [], PKV = [];
  var TTL = 30000, TIMER = null;
  var CAPBIN = ['FAS_CONTROL_ENABLED', 'FAS_LOCK_MIN_MAX', 'SCENE_DYN', 'AUX_DYN_MIN', 'BASELINE_INIT_ENABLE'];
  var TABS = [['home', '首页'], ['func', '功能'], ['monitor', '监控'], ['about', '关于']];
  var PAGES = [['home'], ['func'], ['monitor'], ['about'], ['cap'], ['aux'], ['learn'], ['scene'],
    ['fas'], ['fg'], ['baseline'], ['logs'], ['apps'], ['spk'], ['pkgs-ignore'], ['pkgs-ime']];
  var PARENT = { cap: 'func', aux: 'func', learn: 'func', scene: 'func', fas: 'func', fg: 'func',
    baseline: 'func', logs: 'func', apps: 'func', spk: 'scene', 'pkgs-ignore': 'fg', 'pkgs-ime': 'fg' };
  var KINDS = [['media', '媒体'], ['music', '音乐'], ['social', '社交'], ['reading', '阅读'],
    ['navigation', '导航'], ['camera', '相机']];
  var KMAP = { media: '媒体', music: '音乐', social: '社交', reading: '阅读', navigation: '导航', camera: '相机' };

  window.__pdMonTimer = null;

  /* ── 基础工具 ── */
  function exec(cmd) { return window.pdExec ? window.pdExec(cmd) : Promise.reject(new Error('bridge 未加载')); }
  function api(cmd) {
    if (!MOD) return Promise.reject(new Error('模块路径未就绪'));
    return exec('sh ' + MOD + '/webroot/api.sh ' + cmd);
  }
  function trim(s) { return String(s == null ? '' : s).replace(/^\s+|\s+$/g, ''); }
  function isErr(s) { return trim(s).indexOf('ERR:') === 0; }
  function errText(s) {
    var t = trim(s && s.message ? s.message : s);
    if (t.indexOf('ERR:') === 0) t = trim(t.slice(4));
    return t || '操作失败';
  }
  function parseJson(s) {
    var t = trim(s);
    if (!t) return null;
    var c = t.charAt(0);
    if (c !== '{' && c !== '[') return null;
    try { return JSON.parse(t); } catch (e) { return null; }
  }
  function esc(s) {
    return String(s == null ? '' : s).replace(/&/g, '&amp;').replace(/</g, '&lt;')
      .replace(/>/g, '&gt;').replace(/"/g, '&quot;');
  }
  function shq(v) {
    v = String(v == null ? '' : v);
    return /^[A-Za-z0-9._,:\/@%+=~-]+$/.test(v) ? v : "'" + v.replace(/'/g, '') + "'";
  }
  function $(id) { return document.getElementById(id); }
  function pgEl(p) { return $('pd-pg-' + p); }
  function numOk(x) { var n = Number(x); return !isNaN(n) && n > 0; }
  function mhz(x) { return Math.round(Number(x || 0) / 1000); }
  function gpuMhz(x) { x = Number(x || 0); return x >= 10000000 ? Math.round(x / 1000000) : mhz(x); }
  function pctw(x, hw) {
    hw = Number(hw || 0);
    if (!(hw > 0)) return 0;
    return Math.max(0, Math.min(100, Number(x || 0) / hw * 100));
  }
  function splitList(s) {
    var raw = trim(s);
    if (!raw) return [];
    return raw.replace(/[,;]/g, ' ').split(/\s+/).filter(function (x) { return !!x; });
  }
  function toast(msg, bad) {
    var t = $('pd-toast');
    if (!t) return;
    t.textContent = String(msg == null ? '' : msg);
    t.className = 'pd-toast show' + (bad ? ' err' : '');
    if (TIMER) clearTimeout(TIMER);
    TIMER = setTimeout(function () { t.className = 'pd-toast'; }, 3000);
  }

  /* ── 样式（作用域限定在 #pd-shell，不污染打包产物） ── */
  var CSS = ''
    + '#pd-shell{position:fixed;top:0;left:0;right:0;bottom:0;z-index:2147483000;background:#0b0d12;color:#e8edf6;font:15px/1.5 -apple-system,BlinkMacSystemFont,"PingFang SC","Microsoft YaHei",sans-serif;-webkit-text-size-adjust:100%;text-size-adjust:100%;display:flex;flex-direction:column;overflow:hidden}'
    + '#pd-shell *{box-sizing:border-box;-webkit-tap-highlight-color:transparent}#pd-shell button{font-family:inherit;cursor:pointer}'
    + '#pd-shell .pd-pages{position:relative;flex:1 1 auto;min-height:0}'
    + '#pd-shell .pd-pg{position:absolute;top:0;left:0;right:0;bottom:0;overflow-y:auto;-webkit-overflow-scrolling:touch;display:none;padding:14px 12px 18px}'
    + '#pd-shell .pd-pg.on{display:block}'
    + '#pd-shell .pd-tabbar{flex:0 0 auto;display:flex;margin:0 12px;padding:7px 6px calc(7px + env(safe-area-inset-bottom));margin-bottom:calc(10px + env(safe-area-inset-bottom));background:#151922;border-radius:22px;box-shadow:0 -6px 20px rgba(0,0,0,.45)}'
    + '#pd-shell .pd-tabbar button{flex:1 1 0;border:0;background:none;color:#7d8798;font-size:11px;font-weight:600;padding:6px 4px 5px;border-radius:16px;display:flex;flex-direction:column;align-items:center;gap:4px}'
    + '#pd-shell .pd-tabbar i{display:block;width:7px;height:7px;border-radius:50%;background:currentColor}'
    + '#pd-shell .pd-tabbar button.on{color:#4f8cff;background:rgba(79,140,255,.12)}'
    + '#pd-shell .pg-hd{display:flex;align-items:baseline;justify-content:space-between;gap:8px;padding:2px 4px 10px}'
    + '#pd-shell .pg-hd b{font-size:19px;font-weight:700;letter-spacing:.3px}#pd-shell .pg-hd .ver{font-size:11px;color:#8b95a7}'
    + '#pd-shell .c{background:#151922;border-radius:16px;padding:12px 14px;margin:0 0 12px}'
    + '#pd-shell .ch{font-size:12px;font-weight:600;letter-spacing:.5px;color:#8b95a7;margin-bottom:5px;display:flex;align-items:center;justify-content:space-between;gap:8px}'
    + '#pd-shell .ch .tag{font-size:11px;font-weight:500;color:#8b95a7}'
    + '#pd-shell .r{display:flex;align-items:center;gap:10px;padding:9px 0;min-height:44px;border-top:1px solid rgba(255,255,255,.06)}'
    + '#pd-shell .c > .ch + .r,#pd-shell .c > .r:first-child{border-top:0}'
    + '#pd-shell .lb{flex:1 1 auto;min-width:0}#pd-shell .lb b{font-size:13.5px;font-weight:500;display:block}'
    + '#pd-shell .lb .ds{font-size:11px;color:#8b95a7;display:block;margin-top:2px;line-height:1.45}'
    + '#pd-shell .lb .why{font-size:11px;color:#ffb020;display:block;margin-top:2px}#pd-shell .r.na .lb b{color:#8b95a7}'
    + '#pd-shell .un{font-size:11.5px;color:#8b95a7;flex:0 0 auto}'
    + '#pd-shell .sw{width:44px;height:26px;border-radius:13px;background:rgba(255,255,255,.16);position:relative;border:0;padding:0;flex:0 0 auto}'
    + '#pd-shell .sw i{position:absolute;top:3px;left:3px;width:20px;height:20px;border-radius:50%;background:#fff;transition:left .16s;display:block}'
    + '#pd-shell .sw.on{background:#34c759}#pd-shell .sw.on i{left:21px}#pd-shell .sw[disabled]{opacity:.4}'
    + '#pd-shell .ni{width:78px;height:34px;border-radius:9px;border:1px solid rgba(255,255,255,.14);background:#0f131b;color:#e8edf6;text-align:right;padding:0 8px;font-size:14px;flex:0 0 auto}'
    + '#pd-shell .ti{width:100%;max-width:200px;height:34px;border-radius:9px;border:1px solid rgba(255,255,255,.14);background:#0f131b;color:#e8edf6;padding:0 9px;font-size:13px;flex:1 1 auto;min-width:0}'
    + '#pd-shell .sg{display:flex;gap:4px;background:rgba(255,255,255,.06);padding:3px;border-radius:10px;flex:0 0 auto}'
    + '#pd-shell .sg button{border:0;background:transparent;color:#8b95a7;font-size:12px;padding:6px 9px;border-radius:8px;min-height:30px}'
    + '#pd-shell .sg button.on{background:#4f8cff;color:#fff}#pd-shell .sg button[disabled]{opacity:.35}'
    + '#pd-shell .ss{height:34px;border-radius:9px;border:1px solid rgba(255,255,255,.14);background:#0f131b;color:#e8edf6;font-size:13px;padding:0 6px;flex:0 0 auto}'
    + '#pd-shell .pbx{display:flex;align-items:center;gap:8px;flex:0 0 auto}'
    + '#pd-shell .sr{-webkit-appearance:none;appearance:none;width:104px;height:26px;background:transparent}'
    + '#pd-shell .sr::-webkit-slider-runnable-track{height:4px;border-radius:2px;background:rgba(255,255,255,.18)}'
    + '#pd-shell .sr::-webkit-slider-thumb{-webkit-appearance:none;width:18px;height:18px;border-radius:50%;background:#4f8cff;margin-top:-7px}'
    + '#pd-shell .sr[disabled]{opacity:.4}'
    + '#pd-shell .lnk{border:0;background:rgba(79,140,255,.16);color:#8fb6ff;font-size:12px;padding:7px 11px;border-radius:9px;min-height:34px;flex:0 0 auto}'
    + '#pd-shell .subhd{position:sticky;top:0;z-index:3;display:flex;align-items:center;gap:10px;padding:4px 0 10px;background:#0b0d12}'
    + '#pd-shell .subhd .back{width:36px;height:36px;border-radius:12px;border:0;background:#151922;color:#e8edf6;font-size:20px;line-height:1;padding:0 0 2px;flex:0 0 auto}'
    + '#pd-shell .subhd b{font-size:17px;font-weight:600}#pd-shell .hd-d{font-size:11.5px;color:#8b95a7;margin:-2px 4px 12px;line-height:1.5}'
    + '#pd-shell .sub{display:block}'
    + '#pd-shell .big3{display:grid;grid-template-columns:repeat(3,1fr);gap:10px;margin-bottom:12px}'
    + '#pd-shell .big3 .bx{background:#151922;border-radius:15px;padding:12px 6px;text-align:center;border:0;color:inherit}'
    + '#pd-shell .big3 .bx b{display:block;font-size:23px;font-weight:700;line-height:1.15}#pd-shell .big3 .bx span{display:block;font-size:11px;color:#8b95a7;margin-top:3px}'
    + '#pd-shell .tile{display:flex;align-items:center;gap:12px;width:100%;padding:13px 14px;border-radius:15px;background:#151922;border:0;color:inherit;text-align:left;margin:0 0 10px}'
    + '#pd-shell .tile .n{flex:0 0 auto;width:26px;height:26px;border-radius:9px;background:rgba(79,140,255,.18);color:#8fb6ff;font-size:12px;display:flex;align-items:center;justify-content:center}'
    + '#pd-shell .tile .tx{flex:1 1 auto;min-width:0}#pd-shell .tile .tx b{display:block;font-size:14.5px;font-weight:600}'
    + '#pd-shell .tile .tx span{display:block;font-size:11.5px;color:#8b95a7;margin-top:2px;line-height:1.45}#pd-shell .tile .ar{color:#4f5b70;font-size:18px;flex:0 0 auto}'
    + '#pd-shell .badges{display:flex;flex-wrap:wrap;gap:6px;margin-bottom:10px}'
    + '#pd-shell .bd{font-size:11px;padding:4px 9px;border-radius:9px;background:rgba(255,255,255,.07);color:#cfd8e6}'
    + '#pd-shell .bd.ok{background:rgba(52,199,89,.18);color:#68d98a}#pd-shell .bd.no{background:rgba(255,95,87,.16);color:#ff8b84}'
    + '#pd-shell .bd.ac{background:rgba(79,140,255,.18);color:#8fb6ff}'
    + '#pd-shell .kv{display:flex;align-items:baseline;justify-content:space-between;gap:10px;padding:7px 0;border-top:1px solid rgba(255,255,255,.06);font-size:13px}'
    + '#pd-shell .c > .ch + .kv,#pd-shell .c > .kv:first-child{border-top:0}'
    + '#pd-shell .kv span{color:#8b95a7;flex:0 0 auto}#pd-shell .kv b{font-weight:500;text-align:right;word-break:break-all}'
    + '#pd-shell .cl{padding:8px 0;border-top:1px solid rgba(255,255,255,.06)}#pd-shell .cl:first-of-type{border-top:0;padding-top:0}'
    + '#pd-shell .cl-h{display:flex;align-items:baseline;gap:6px;font-size:12.5px}#pd-shell .cl-h b{font-weight:600}'
    + '#pd-shell .cl-h .cg{color:#8b95a7;font-size:11px}#pd-shell .cl-h .cf{margin-left:auto;font-variant-numeric:tabular-nums;color:#cfd8e6}'
    + '#pd-shell .bar{position:relative;height:6px;border-radius:3px;background:rgba(255,255,255,.1);margin-top:7px}'
    + '#pd-shell .bar i{position:absolute;top:0;bottom:0;background:rgba(79,140,255,.35);border-radius:3px}#pd-shell .bar u{position:absolute;top:-3px;width:3px;height:12px;border-radius:2px;background:#4f8cff}'
    + '#pd-shell .stale .cf,#pd-shell .stale .kv b{color:#6b7688}'
    + '#pd-shell .stale-note{font-size:12.5px;color:#ffb020;background:rgba(255,176,32,.12);border-radius:10px;padding:8px 10px;margin-bottom:10px;line-height:1.5}'
    + '#pd-shell .stale-note em{display:block;font-style:normal;font-size:11px;color:#a08a5c;margin-top:3px}'
    + '#pd-shell .hint{font-size:11.5px;color:#8b95a7;line-height:1.5;margin:6px 2px 0}'
    + '#pd-shell .log{font-family:ui-monospace,SFMono-Regular,Menlo,monospace;font-size:11px;line-height:1.5;white-space:pre-wrap;word-break:break-all;background:#0f131b;border-radius:10px;padding:10px;color:#a7b1c2;max-height:48vh;overflow:auto}'
    + '#pd-shell .li{display:flex;align-items:center;gap:10px;font-size:12px;color:#a7b1c2;padding:6px 0;border-top:1px solid rgba(255,255,255,.06)}'
    + '#pd-shell .li:first-child{border-top:0}#pd-shell .li .pk{flex:1 1 auto;color:#cfd8e6;word-break:break-all}'
    + '#pd-shell .pd-toast{position:fixed;left:50%;bottom:108px;transform:translateX(-50%) translateY(12px);background:#1d2430;color:#e8edf6;padding:10px 18px;border-radius:13px;font-size:13px;max-width:86vw;text-align:center;opacity:0;pointer-events:none;transition:.22s;z-index:2147483600}'
    + '#pd-shell .pd-toast.show{opacity:1;transform:translateX(-50%) translateY(0)}#pd-shell .pd-toast.err{color:#ff8b84}'
    + '#pd-shell .nobar{margin:0 0 12px;padding:12px 14px;border-radius:14px;background:rgba(255,95,87,.12);color:#ff8b84;font-size:12.5px;line-height:1.5}'
    + '#pd-shell .nobar span{display:block;color:#8b95a7;margin-top:5px;font-size:11.5px}'
    + '#pd-ui-back{position:fixed;left:12px;bottom:12px;z-index:2147483600;background:#151922;color:#8fb6ff;border:0;border-radius:12px;padding:9px 13px;font-size:12px;box-shadow:0 6px 18px rgba(0,0,0,.5)}';

  /* ── 配置层：整表批量读 + 1.2s 防抖写 + 30s 缓存 ── */
  function confEnsure(keys, done) {
    if (!MOD) { done && done(); return; }
    var need = [], now = Date.now(), i, k;
    for (i = 0; i < keys.length; i++) {
      k = keys[i];
      if (!k) continue;
      if (!(k in CONF) || (now - (TIMES[k] || 0)) > TTL) need.push(k);
    }
    if (!need.length) { done && done(); return; }
    fetchKeys(need, function () { done && done(); });
  }
  // 优先整表（conf_get 无参一次返回全部键，1 次 fork）；若后端改成 conf_get K，退回并发 6 个一批
  function fetchKeys(keys, done) {
    api('conf_get').then(function (out) {
      var obj = parseJson(out);
      if (!obj || typeof obj !== 'object' || obj instanceof Array) { batchKeys(keys, done); return; }
      var got = 0, now = Date.now(), i, k;
      for (i = 0; i < keys.length; i++) {
        k = keys[i];
        if (obj[k] === undefined) continue;
        CONF[k] = String(obj[k]);
        TIMES[k] = now;
        got++;
      }
      if (!got) { batchKeys(keys, done); return; }
      done && done();
    }).catch(function () { batchKeys(keys, done); });
  }
  function batchKeys(keys, done) {
    var i = 0;
    function step() {
      if (i >= keys.length) { done && done(); return; }
      var part = keys.slice(i, i + 6), jobs = [], j;
      i += 6;
      for (j = 0; j < part.length; j++) jobs.push(oneKey(part[j]));
      Promise.all(jobs).then(step, step);
    }
    step();
  }
  function oneKey(k) {
    return api('conf_get ' + k).then(function (out) {
      var t = trim(out);
      if (isErr(t)) return;
      if (t.charAt(0) === '{') {
        var o = parseJson(t);
        if (o && o[k] !== undefined) t = String(o[k]);
      }
      CONF[k] = t;
      TIMES[k] = Date.now();
    }).catch(function () {});
  }
  function invalidate(keys) { for (var i = 0; i < keys.length; i++) { delete CONF[keys[i]]; TIMES[keys[i]] = 0; } }
  function confSet(k, v, cb) {
    var now = Date.now();
    if (LOCKS[k] && (now - LOCKS[k]) < 1200) { cb && cb(true); return; }
    LOCKS[k] = now;
    api('conf_set ' + k + ' ' + shq(v)).then(function (out) {
      var t = trim(out);
      if (isErr(t)) { cb && cb(false, t); return; }
      CONF[k] = String(v);
      TIMES[k] = Date.now();
      onChanged(k, v);
      cb && cb(true);
    }).catch(function (e) { cb && cb(false, errText(e)); });
  }
  function onChanged(k, v) {
    if (k === 'ENGINE') { ENGINE = String(v) === 'sh' ? 'sh' : 'bin'; applyCaps(); }
    else if (k === 'AUX_MODE') applyCond('aux');
    else if (k === 'LIMIT_MODE' || k === 'AUX_ENABLED' || k === 'PROFILE_SELF_CALIBRATE' || k === 'GAME_TAKEOVER') syncQuick();
    else if (k === 'FG_IGNORE_PKGS' || k === 'FG_IME_PKGS') { var c = CTL[k]; if (c && c.set) c.set(v); }
    if (k === 'ENGINE' || k === 'LIMIT_MODE') renderHome();
  }

  /* ── 控件工厂 ── */
  function I(k, l, t, x) {
    var o = { k: k, l: l, t: t || 'num' };
    if (x) for (var p in x) o[p] = x[p];
    return o;
  }
  function mkUnit(u) { var s = document.createElement('span'); s.className = 'un'; s.textContent = u; return s; }
  function rowShell(item) {
    var row = document.createElement('div'), lb = document.createElement('div');
    var b = document.createElement('b'), why = document.createElement('span');
    row.className = 'r';
    row.setAttribute('data-k', item.k);
    lb.className = 'lb';
    b.textContent = item.l;
    lb.appendChild(b);
    if (item.d) { var ds = document.createElement('span'); ds.className = 'ds'; ds.textContent = item.d; lb.appendChild(ds); }
    why.className = 'why';
    lb.appendChild(why);
    row.appendChild(lb);
    return { row: row, why: why };
  }
  function mkCtl(item) {
    var sh = rowShell(item), row = sh.row, why = sh.why;
    var nodes = [], set = null, dis = null, capVal = null, i, t = item.t || 'num';
    if (t === 'sw') {
      var onV = item.on || '1', offV = item.off || '0', btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'sw';
      btn.innerHTML = '<i></i>';
      var paint = function (on) { btn.className = 'sw' + (on ? ' on' : ''); };
      btn.onclick = function () {
        if (btn.disabled) return;
        var next = btn.className.indexOf('on') < 0;
        paint(next);
        confSet(item.k, next ? onV : offV, function (ok, err) {
          if (ok) return;
          paint(!next);
          toast(errText(err), true);
        });
      };
      nodes.push(btn);
      set = function (v) { paint(String(v == null ? '' : v) === onV); };
      dis = function (on) { btn.disabled = !!on; };
    } else if (t === 'num' || t === 'dec') {
      var inp = document.createElement('input');
      inp.type = 'number';
      inp.className = 'ni';
      inp.setAttribute('inputmode', t === 'num' ? 'numeric' : 'decimal');
      if (t === 'dec') inp.setAttribute('step', 'any');
      if (item.min != null) inp.setAttribute('min', item.min);
      if (item.max != null) inp.setAttribute('max', item.max);
      inp.addEventListener('change', function () {
        var v = trim(inp.value), old = CONF[item.k] == null ? '' : String(CONF[item.k]);
        if (v === '' || v === old) return;
        confSet(item.k, v, function (ok, err) {
          if (ok) return;
          inp.value = old;
          toast(errText(err), true);
        });
      });
      inp.addEventListener('keydown', function (e) { if (e.key === 'Enter' || e.keyCode === 13) inp.blur(); });
      nodes.push(inp);
      if (item.u) nodes.push(mkUnit(item.u));
      set = function (v) { inp.value = v == null ? '' : String(v); };
      dis = function (on) { inp.disabled = !!on; };
    } else if (t === 'pct') {
      var box = document.createElement('div');
      var sl = document.createElement('input'), nv = document.createElement('input');
      var prev = '1';
      box.className = 'pbx';
      sl.type = 'range'; sl.min = '1'; sl.max = '100'; sl.step = '1'; sl.className = 'sr';
      nv.type = 'number'; nv.className = 'ni'; nv.style.width = '62px';
      nv.setAttribute('inputmode', 'numeric'); nv.setAttribute('min', '1'); nv.setAttribute('max', '100');
      var put = function (v) { prev = v; sl.value = v; nv.value = v; };
      var push = function (raw) {
        var n = parseInt(raw, 10);
        if (isNaN(n)) n = 1;
        n = Math.max(1, Math.min(100, n));
        var v = String(n), old = prev;
        put(v);
        confSet(item.k, v, function (ok, err) {
          if (ok) return;
          put(old);
          toast(errText(err), true);
        });
      };
      sl.addEventListener('input', function () { nv.value = sl.value; });
      sl.addEventListener('change', function () { push(sl.value); });
      nv.addEventListener('change', function () { push(nv.value); });
      nv.addEventListener('keydown', function (e) { if (e.key === 'Enter' || e.keyCode === 13) nv.blur(); });
      box.appendChild(sl); box.appendChild(nv); box.appendChild(mkUnit(item.u || '%'));
      nodes.push(box);
      set = function (v) { put(String(Math.max(1, Math.min(100, parseInt(v, 10) || 1)))); };
      dis = function (on) { sl.disabled = !!on; nv.disabled = !!on; };
    } else if (t === 'txt') {
      var ti = document.createElement('input');
      ti.type = 'text';
      ti.className = 'ti';
      ti.addEventListener('change', function () {
        var v = trim(ti.value), old = CONF[item.k] == null ? '' : String(CONF[item.k]);
        if (v === old) return;
        confSet(item.k, v, function (ok, err) {
          if (ok) return;
          ti.value = old;
          toast(errText(err), true);
        });
      });
      ti.addEventListener('keydown', function (e) { if (e.key === 'Enter' || e.keyCode === 13) ti.blur(); });
      nodes.push(ti);
      set = function (v) { ti.value = v == null ? '' : String(v); };
      dis = function (on) { ti.disabled = !!on; };
    } else if (t === 'seg' || t === 'sel') {
      var opts = item.o || [];
      if (t === 'seg' && opts.length && opts.length <= 4) {
        var sg = document.createElement('div'), bts = [];
        sg.className = 'sg';
        var mark = function (v) {
          for (var j = 0; j < bts.length; j++) bts[j].className = bts[j].getAttribute('data-v') === String(v == null ? '' : v) ? 'on' : '';
        };
        for (i = 0; i < opts.length; i++) {
          (function (o) {
            var b = document.createElement('button');
            b.type = 'button';
            b.textContent = o[1];
            b.setAttribute('data-v', o[0]);
            b.onclick = function () {
              if (b.disabled) return;
              var old = CONF[item.k];
              mark(o[0]);
              confSet(item.k, o[0], function (ok, err) {
                if (ok) return;
                mark(old);
                toast(errText(err), true);
              });
            };
            bts.push(b);
            sg.appendChild(b);
          })(opts[i]);
        }
        nodes.push(sg);
        set = function (v) { mark(v); };
        dis = function (on) { for (var j = 0; j < bts.length; j++) bts[j].disabled = !!on; };
        if (item.cap) {
          capVal = function (val, off) {
            for (var j = 0; j < bts.length; j++) {
              if (bts[j].getAttribute('data-v') !== val) continue;
              bts[j].disabled = !!off;
              bts[j].title = off ? '不可用（需要 bin 引擎）' : '';
            }
          };
        }
      } else {
        var sel = document.createElement('select');
        sel.className = 'ss';
        for (i = 0; i < opts.length; i++) {
          var op = document.createElement('option');
          op.value = opts[i][0];
          op.textContent = opts[i][1];
          sel.appendChild(op);
        }
        sel.addEventListener('change', function () {
          var old = CONF[item.k], v = sel.value;
          confSet(item.k, v, function (ok, err) {
            if (ok) return;
            sel.value = old == null ? '' : String(old);
            toast(errText(err), true);
          });
        });
        nodes.push(sel);
        set = function (v) { sel.value = v == null ? '' : String(v); };
        dis = function (on) { sel.disabled = !!on; };
      }
    } else if (t === 'link') {
      var lk = document.createElement('button');
      lk.type = 'button';
      lk.className = 'lnk';
      lk.onclick = function () { go(item.go, item.arg ? { kind: item.arg } : null); };
      nodes.push(lk);
      set = function (v) { var n = splitList(v).length; lk.textContent = n ? (n + ' 项 ›') : '未设置 ›'; };
    }
    for (i = 0; i < nodes.length; i++) if (nodes[i]) row.appendChild(nodes[i]);
    CTL[item.k] = {
      row: row, why: why, item: item, set: set || function () {}, capVal: capVal,
      dis: function (on) {
        row.className = 'r' + (on ? ' na' : '');
        why.textContent = on ? '不可用（需要 bin 引擎）' : '';
        if (dis) dis(on);
      }
    };
    return row;
  }
  function applyCaps() {
    var isSh = ENGINE === 'sh';
    for (var i = 0; i < CAPBIN.length; i++) {
      var c = CTL[CAPBIN[i]];
      if (c && c.dis) c.dis(isSh);
    }
    if (CTL.LIMIT_MODE && CTL.LIMIT_MODE.capVal) CTL.LIMIT_MODE.capVal('scene', isSh);
  }

  /* ── 页面 × 配置键（SPEC §2 逐键对应） ── */
  DEF.cap = {
    t: '限频总控', d: '日用封顶、运行引擎与采样节奏。改动写入 powerd.conf，守护下一轮生效。',
    g: [
      { h: '运行方式', it: [
        I('LIMIT_MODE', '限频模式', 'seg', { o: [['off', '关闭'], ['basic', '基础'], ['advanced', '进阶'], ['scene', '接管']], cap: 'scene', d: '基础=只压上限；进阶=加辅助调速与场景联动；接管=每簇 min 与 max 都归引擎（即「动态调频」）' }),
        I('ENGINE', '运行引擎', 'seg', { o: [['bin', '二进制'], ['sh', '脚本']], d: '二进制功能全、更省电；脚本兼容性更好' }),
        I('FG_BACKEND', '前台检测后端', 'seg', { o: [['auto', '自动'], ['cpuset', 'cpuset'], ['dumpsys', 'dumpsys']], d: '自动 = 推送 + cpuset + 进程存活（零 fork）；dumpsys 仅特殊 ROM 逃生用，游戏全屏可能卡死主循环' }),
        I('INTERVAL', '采样间隔', 'num', { u: '秒', d: '守护每轮采样的间隔，2~60' }),
        I('CPU_GOVERNOR', 'CPU 调速器', 'txt', { d: '留空=不改系统调速器；只接受本机支持的名字' }),
        I('LOG_FILE', '日志文件', 'txt', { d: '必须位于模块目录内' })
      ] },
      { h: '前台检测（高级）', it: [
        I('FG_PUSH_TTL_MS', '推送有效期', 'num', { u: 'ms', d: 'App 心跳必须快于此值；默认 6000' }),
        I('FG_LASTGOOD_SEC', 'last_good 窗口', 'num', { u: '秒', d: 'cpuset 读空时沿用上一个前台的时长；0 = 关闭' })
      ] },
      { h: '日用封顶', it: [
        I('CPU_PCT_BIG', '大核封顶', 'pct'), I('CPU_PCT_MID2', '中大核封顶', 'pct'),
        I('CPU_PCT_MID', '中核封顶', 'pct'), I('CPU_PCT_LITTLE', '小核封顶', 'pct'),
        I('GPU_PCT', 'GPU 封顶', 'pct')
      ] },
      { h: '开关', it: [
        I('GPU_BOOST_CONTROL', 'GPU 动态上限', 'sw', { d: '按负载在封顶附近浮动' }),
        I('GPU_CEIL_ONLY', '只抬上限不压低', 'sw'),
        I('PROFILE_AUTO', '自动机型适配', 'sw', { d: '按 SoC 自动挑基线表' }),
        I('PROFILE_GOV_PARAMS', '下发调速器参数', 'sw')
      ] },
      { h: '接管窗口（仅「接管」模式生效）', when: function () { return CONF.LIMIT_MODE === 'scene'; }, it: [
        I('TAKEOVER_WRITE_MIN', '连下限一起接管', 'sw', { d: '关=只压上限，min 完全交回系统（默认）；开=每簇 min 也归引擎' }),
        I('TAKEOVER_LOAD_MIN', '下限随负载爬', 'sw', { d: '仅「连下限一起接管」时生效：负载越高，窗口下限越靠近上限' }),
        I('TAKEOVER_MIN_PCT', '下限起点', 'pct', { d: '窗口下限至少为硬件上限的这个百分比；8E5 建议 40（低效区以下不干活）' }),
        I('TAKEOVER_MIN_STEP_PCT', '下限步进', 'pct', { d: '变化小于硬件上限的这个比例就不写，避免每轮抖动' }),
        I('TAKEOVER_MIN_DWELL_SEC', '下限驻留', 'num', { u: '秒', d: '同一簇两次下限写入的最短间隔' }),
        I('TAKEOVER_MIN_FLOOR_ONLY', '下限只抬不压', 'sw', { d: '开启后自己写过的下限也不再往下收（最保守）' })
      ] }
    ]
  };

  DEF.aux = {
    t: '辅助调速器', d: '在日用封顶基础上按负载与温度上下浮动；阶梯模式按阈值加减档。',
    g: [
      { h: '基础', it: [
        I('AUX_ENABLED', '启用辅助调速', 'sw'),
        I('AUX_MODE', '调节方式', 'seg', { o: [['scene', '场景感知'], ['step', '阶梯阈值']], d: '场景感知按前台类型；阶梯阈值按负载门限加减档' }),
        I('AUX_SAMPLE_MS', '采样周期', 'num', { u: 'ms', d: '100~5000' }),
        I('AUX_MIN_DWELL_SEC', '最小驻留', 'num', { u: '秒', d: '两次调档的最短间隔' }),
        I('AUX_TEMP_C', '温度上限', 'num', { u: '℃', d: '超过后只降不升' })
      ] },
      { h: '负载门限', it: [
        I('AUX_LOAD_LOW', '低载门限', 'pct'), I('AUX_LOAD_MID', '中载门限', 'pct'), I('AUX_LOAD_HIGH', '高载门限', 'pct'),
        I('AUX_PCT_LOW', '低载时封顶', 'pct'), I('AUX_PCT_MID', '中载时封顶', 'pct'), I('AUX_PCT_HIGH', '高载时封顶', 'pct')
      ] },
      { h: '频率步进', it: [
        I('AUX_RAMP_UP_MHZ', '升频步进', 'num', { u: 'MHz' }), I('AUX_RAMP_DOWN_MHZ', '降频步进', 'num', { u: 'MHz' })
      ] },
      { h: '下限与护栏', it: [
        I('AUX_MIN_RATIO', '普通核下限', 'pct'), I('AUX_MIN_RATIO_PRIME', '超大核下限', 'pct'),
        I('AUX_MIN_RATIO_MID', '中核下限', 'pct'), I('AUX_MIN_RATIO_LITTLE', '小核下限', 'pct'),
        I('AUX_DYN_MIN', '动态下限', 'sw', { cap: 'bin', d: '实时抬降 min，需要 bin 引擎' }),
        I('AUX_MIN_FLOOR_ONLY', '只抬下限', 'sw'), I('AUX_GOV_GUARD', '调速器护栏', 'sw')
      ] },
      { h: '阶梯阈值（仅阶梯模式生效）', when: function () { return CONF.AUX_MODE === 'step'; }, it: [
        I('AUX_UP', '升频阈值', 'pct', { d: '负载高于此值升档' }),
        I('AUX_DOWN', '降频阈值', 'pct', { d: '必须小于升频阈值' }),
        I('AUX_FLOOR', '频率下限', 'pct'), I('AUX_STEP_UP', '上调节数', 'num'), I('AUX_STEP_DOWN', '下调节数', 'num'),
        I('AUX_HYST', '回差', 'num', { u: '%' }), I('AUX_PRIME_BIAS', '超大核偏置', 'num', { u: '%' })
      ] }
    ]
  };

  DEF.learn = {
    t: '智能学习', d: '按实测帧率与热事件自校准甜点百分比，学到的值落盘后重启沿用。',
    g: [
      { h: '自校准', it: [
        I('PROFILE_SELF_CALIBRATE', '启用智能学习', 'sw'),
        I('PROFILE_CAL_INTERVAL_SEC', '校准间隔', 'num', { u: '秒', d: '30~86400' }),
        I('PROFILE_CAL_STEP', '单次步进', 'num', { u: '%', d: '1~10' }),
        I('PROFILE_CAL_MIN_PCT', '下限', 'num', { u: '%' }), I('PROFILE_CAL_MAX_PCT', '上限', 'num', { u: '%' }),
        I('PROFILE_CAL_HOT_C', '热事件温度', 'num', { u: '℃' }), I('PROFILE_CAL_PINNED_RATIO', '钉住比例', 'num', { u: '%' })
      ] }
    ],
    extra: function (wrap) {
      var card = document.createElement('div');
      card.className = 'c';
      card.innerHTML = '<div class="ch">当前学到的值<span class="tag" id="pd-lr-at">—</span></div>'
        + '<div class="kv"><span>甜点封顶</span><b id="pd-lr-pct">—</b></div>'
        + '<div class="kv"><span>上调次数</span><b id="pd-lr-up">—</b></div>'
        + '<div class="kv"><span>下调次数</span><b id="pd-lr-dn">—</b></div>'
        + '<div class="hint">数据来自监控接口；未运行或数据过期时显示「—」。</div>';
      wrap.appendChild(card);
    },
    after: function () { loadLearn(); }
  };

  DEF.scene = {
    t: '场景限频', d: '按前台应用类型给不同封顶；包名清单在下面进第三级维护。',
    g: [
      { h: '总开关', it: [
        I('SCENE_ENABLED', '启用场景限频', 'sw'),
        I('SCENE_LIMIT_IN_APPS', '普通应用内限频', 'sw'), I('SCENE_LIMIT_IN_GAMES', '游戏内限频', 'sw'),
        I('SCENE_STAT_METHOD', '负载统计方式', 'seg', { o: [['1', 'stat'], ['2', 'schedstat'], ['3', 'perf']] })
      ] },
      { h: '场景封顶', it: [
        I('SCENE_INTERACTIVE_PCT', '交互', 'pct'), I('SCENE_STATIC_PCT', '静态页', 'pct'),
        I('SCENE_MEDIA_PCT', '媒体', 'pct'), I('SCENE_MUSIC_PCT', '音乐', 'pct'),
        I('SCENE_SOCIAL_PCT', '社交', 'pct'), I('SCENE_READING_PCT', '阅读', 'pct'),
        I('SCENE_NAV_PCT', '导航', 'pct'), I('SCENE_CAMERA_PCT', '相机', 'pct')
      ] },
      { h: '分簇与削峰', it: [
        I('SCENE_PRIME_PCT', '超大核封顶', 'pct'), I('SCENE_MID_PCT', '中核封顶', 'pct'),
        I('SCENE_LITTLE_PCT', '小核封顶', 'pct'),
        I('SCENE_BIG_OFFSET', '大核偏移', 'num', { u: '%', d: '0~40' }),
        I('SCENE_TOP_SHAVE', '削峰档数', 'num', { u: '档', d: '0~5' }),
        I('SCENE_TOP_SHAVE_PROTECT_PRIME', '削峰保护超大核', 'sw'),
        I('SCENE_MIN_DWELL_SEC', '最小驻留', 'num', { u: '秒' })
      ] },
      { h: '动态收紧', it: [
        I('SCENE_DYN', '负载动态收紧', 'sw', { cap: 'bin', d: '需要 bin 引擎' }),
        I('SCENE_DYN_HIGH', '高载阈值', 'pct'), I('SCENE_DYN_LOW', '低载阈值', 'pct'),
        I('SCENE_DYN_STEP', '收紧步进', 'pct'), I('SCENE_DYN_FLOOR_PCT', '收紧下限', 'pct'),
        I('SCENE_DYN_INTERVAL_MS', '收紧周期', 'num', { u: 'ms' })
      ] }
    ],
    extra: function (wrap) {
      var card = document.createElement('div'), h = '';
      card.className = 'c';
      for (var i = 0; i < KINDS.length; i++) {
        h += '<div class="r"><div class="lb"><b>' + KINDS[i][1] + '</b></div>'
          + '<button class="lnk" type="button" data-k="' + KINDS[i][0] + '" id="pd-sck-' + KINDS[i][0] + '">管理 ›</button></div>';
      }
      card.innerHTML = '<div class="ch">场景包名清单</div>' + h;
      wrap.appendChild(card);
      var bs = card.querySelectorAll('.lnk');
      for (var j = 0; j < bs.length; j++) {
        (function (b) { b.onclick = function () { go('spk', { kind: b.getAttribute('data-k') }); }; })(bs[j]);
      }
    }
  };

  DEF.fas = {
    t: '游戏 FAS', d: '按实测帧率闭环调频；目标帧率与温度上限决定松紧。',
    g: [
      { h: '总开关', it: [
        I('FAS_CONTROL_ENABLED', '启用 FAS 闭环', 'sw', { cap: 'bin', d: '需要 bin 引擎' }),
        I('FAS_DRY_RUN', '只算不下发', 'sw', { d: '算目标但不写节点' }),
        I('FAS_GAME_CAP_PCT', '游戏内封顶', 'pct')
      ] },
      { h: '目标帧率', it: [
        I('FAS_TARGET_FPS', '目标帧率', 'num', { u: 'fps', d: '30~165' }),
        I('FAS_TARGET_FPS_LEVELS', '多档目标', 'txt', { d: '逗号分隔，如 60,90,120；留空用单值' }),
        I('FAS_MARGIN_FPS', '帧率余量', 'num', { u: 'fps' }), I('FAS_MARGIN_BASE', '基础余量', 'num')
      ] },
      { h: '控制参数', it: [
        I('FAS_KP', '比例系数', 'dec', { d: '小数，如 0.0003' }),
        I('FAS_UTIL_LOW', '利用率低档', 'dec'), I('FAS_UTIL_MID', '利用率中档', 'dec'),
        I('FAS_UTIL_HIGH', '利用率高档', 'dec'), I('FAS_UTIL_GATE', '利用率门控', 'sw'),
        I('FAS_UTIL_REF', '利用率参考值', 'dec'), I('FAS_OFFSET_UPDATE_MS', '偏移更新周期', 'num', { u: 'ms' })
      ] },
      { h: '温度与抖动', it: [
        I('FAS_TEMP_C', '温度上限', 'num', { u: '℃' }), I('FAS_TEMP_STEP', '温度步进', 'dec', { u: '℃' }),
        I('FAS_TEMP_OFFSET_MIN', '温度偏移下限', 'num', { u: '%', d: '可为负，如 -3' }),
        I('FAS_UTIL_OFFSET_MIN', '利用率偏移下限', 'num', { u: '%' }),
        I('FAS_JANK_MS', '抖动判定窗口', 'num', { u: 'ms' }), I('FAS_JANK_FPS_TOL', '抖动帧率容差', 'dec')
      ] },
      { h: '调度细节', it: [
        I('FAS_CTRL_INTERVAL_MS', '控制间隔', 'num', { u: 'ms', d: '0=每拍都算' }),
        I('FAS_CLUSTER_SPREAD_MHZ', '簇间展开', 'num', { u: 'MHz' }),
        I('FAS_LOCK_MIN_MAX', '锁住上下限', 'sw', { cap: 'bin' })
      ] },
      { h: '接管与后台', it: [
        I('GAME_TAKEOVER', '接管方式', 'seg', { o: [['auto', '自动'], ['system', '系统'], ['fas', 'FAS']] }),
        I('GAME_EXIT_GRACE_SEC', '退出宽限', 'num', { u: '秒', d: '5~300' }),
        I('GAME_KEEP_VISIBLE', '可见时保活', 'sw'), I('GAME_KEEP_BG', '后台保活', 'sw'),
        I('GAME_BG_OOM_MAX', '后台 OOM 档位', 'num', { d: '0~1000' }),
        I('GAME_BG_IGNORE', '后台忽略名单', 'txt', { d: '包名，空格分隔' })
      ] }
    ]
  };

  DEF.fg = {
    t: '前台侦测', d: '不依赖无障碍，按窗口栈与可视面积判断前台应用。',
    g: [
      { h: '判定规则', it: [
        I('FG_FREEFORM_GUARD', '自由窗口保护', 'sw'),
        I('FG_MIN_AREA_PCT', '最小可视面积', 'pct'), I('FG_LANDSCAPE_MIN_PCT', '横屏最小面积', 'pct')
      ] },
      { h: '包名清单', it: [
        I('FG_IGNORE_PKGS', '忽略的包名', 'link', { go: 'pkgs-ignore', d: '完全不当前台，也不施加限频' }),
        I('FG_IME_PKGS', '输入法包名', 'link', { go: 'pkgs-ime', d: '输入法弹起时不算前台切换' })
      ] }
    ]
  };

  DEF.baseline = {
    t: '内核基线', d: '开机基线表与调速器内核参数；GOV 参数只在「内核参数调整」打开时下发。',
    g: [
      { h: '基线表', it: [
        I('BASELINE_INIT_ENABLE', '启用开机基线', 'sw', { cap: 'bin' }),
        I('BASELINE_INIT_FILE', '基线文件', 'txt', { d: '模块目录内的路径' }),
        I('BASELINE_INIT_ALLOW_SYS', '允许写系统节点', 'sw'), I('BASELINE_INIT_RESTORE', '退出时还原', 'sw')
      ] },
      { h: '内核参数调整', it: [
        I('GOV_TUNE_ENABLED', '启用内核参数', 'sw', { d: '打开后立刻下发下面的参数' }),
        I('POWERD_SCHEDSTAT', '统计 schedstat', 'sw', { on: '/proc/schedstat', off: '0', d: '开=统计到 /proc/schedstat' })
      ] },
      { h: 'policy0 参数', it: [
        I('GOV_P_POLICY0_UP_THRESHOLD', '升频阈值', 'num'), I('GOV_P_POLICY0_DOWN_THRESHOLD', '降频阈值', 'num'),
        I('GOV_P_POLICY0_FREQ_STEP', '频率步进', 'num'), I('GOV_P_POLICY0_SAMPLING_RATE', '采样率', 'num', { u: 'us' }),
        I('GOV_P_POLICY0_IGNORE_NICE_LOAD', '忽略 nice 负载', 'num')
      ] },
      { h: 'policy6 参数', it: [
        I('GOV_P_POLICY6_UP_THRESHOLD', '升频阈值', 'num'), I('GOV_P_POLICY6_DOWN_THRESHOLD', '降频阈值', 'num'),
        I('GOV_P_POLICY6_FREQ_STEP', '频率步进', 'num'), I('GOV_P_POLICY6_SAMPLING_RATE', '采样率', 'num', { u: 'us' }),
        I('GOV_P_POLICY6_IGNORE_NICE_LOAD', '忽略 nice 负载', 'num')
      ] }
    ]
  };

  /* ── 外壳 ── */
  function shellBuild() {
    if ($('pd-shell')) return;
    var st = document.createElement('style'), sh = document.createElement('div'), html = '', i = 0;
    st.id = 'pd-style';
    st.textContent = CSS;
    (document.head || document.documentElement).appendChild(st);
    sh.id = 'pd-shell';
    html = '<div class="pd-pages" id="pd-pages">';
    for (i = 0; i < PAGES.length; i++) html += '<div class="pd-pg" id="pd-pg-' + PAGES[i][0] + '"></div>';
    html += '</div><div class="pd-tabbar" id="pd-tabbar">';
    for (i = 0; i < TABS.length; i++) {
      html += '<button type="button" data-p="' + TABS[i][0] + '"><i></i><span>' + TABS[i][1] + '</span></button>';
    }
    html += '</div><div class="pd-toast" id="pd-toast"></div>';
    sh.innerHTML = html;
    document.body.appendChild(sh);
    var bs = sh.querySelectorAll('.pd-tabbar button');
    for (i = 0; i < bs.length; i++) {
      (function (b) { b.onclick = function () { go(b.getAttribute('data-p')); }; })(bs[i]);
    }
    ensureBackPill();
  }
  function origFlag() {
    try { return localStorage.getItem('pd_ui_orig') === '1'; } catch (e) { return false; }
  }
  function ensureBackPill() {
    if (!origFlag() || $('pd-ui-back')) return;
    var b = document.createElement('button');
    b.id = 'pd-ui-back';
    b.type = 'button';
    b.textContent = '新版界面';
    b.onclick = function () {
      try { localStorage.setItem('pd_ui_orig', '0'); } catch (e) {}
      var sh = $('pd-shell');
      if (sh) sh.style.display = '';
      if (b.parentNode) b.parentNode.removeChild(b);
      if (!MOD) resolveMod(); else go('home');
    };
    document.body.appendChild(b);
  }
  function applyOrig() {
    if (!$('pd-shell')) return false;
    $('pd-shell').style.display = origFlag() ? 'none' : '';
    if (origFlag()) ensureBackPill();
    return origFlag();
  }
  function noApi() {
    if (window.pdExec) return '';
    return '<div class="nobar"><b>当前管理器没有 WebUI 执行接口</b>'
      + '<span>需要 KernelSU / APatch / MMRL 提供 ksu.exec 桥；界面可浏览，读写配置会失败。</span></div>';
  }

  /* ── 首页 ── */
  var QK = [
    { id: 'limit', l: '限频总开关', d: '关=停止守护并还原频率' },
    { id: 'scene', l: '频率接管', d: '开=每簇 min 与 max 都归引擎（动态调频）；关=退回只压上限', k: 'LIMIT_MODE', on: 'scene', off: 'advanced' },
    { id: 'take', l: '游戏接管', d: '开=交给 FAS 接管游戏频率；关=交还系统', k: 'GAME_TAKEOVER', on: 'fas', off: 'system' },
    { id: 'aux', l: '辅助调速器', d: '按负载与温度动态调节封顶', k: 'AUX_ENABLED', on: '1', off: '0' },
    { id: 'learn', l: '智能学习', d: '自校准甜点百分比', k: 'PROFILE_SELF_CALIBRATE', on: '1', off: '0' }
  ];
  function buildHome() {
    var h = pgEl('home');
    if (!h) return;
    h.innerHTML = noApi()
      + '<div class="pg-hd"><b>自适配动态限频</b><span class="ver" id="pd-hm-ver"></span></div>'
      + '<div class="c" id="pd-hm-st"><div class="ch">运行状态</div><div class="hint">读取中…</div></div>'
      + '<div class="big3" id="pd-hm-big"></div>'
      + '<div class="c"><div class="ch">快捷开关</div><div id="pd-hm-qk"></div></div>';
    buildQuick();
  }
  function qkDef(id) { for (var i = 0; i < QK.length; i++) if (QK[i].id === id) return QK[i]; return null; }
  function buildQuick() {
    var host = $('pd-hm-qk'), h = '', i;
    if (!host || host.getAttribute('data-b')) return;
    host.setAttribute('data-b', '1');
    for (i = 0; i < QK.length; i++) {
      h += '<div class="r"><div class="lb"><b>' + QK[i].l + '</b><span class="ds">' + QK[i].d + '</span></div>'
        + '<button class="sw" type="button" data-q="' + QK[i].id + '"><i></i></button></div>';
    }
    host.innerHTML = h;
    var bs = host.querySelectorAll('.sw');
    for (i = 0; i < bs.length; i++) {
      (function (b) { b.onclick = function () { qkClick(b.getAttribute('data-q')); }; })(bs[i]);
    }
  }
  function paintQk(id, on) {
    var b = document.querySelector('#pd-hm-qk .sw[data-q="' + id + '"]');
    if (b) b.className = 'sw' + (on ? ' on' : '');
  }
  function syncQuick() {
    if (!$('pd-hm-qk')) return;
    paintQk('limit', (CONF.LIMIT_MODE || 'basic') !== 'off');
    for (var i = 1; i < QK.length; i++) paintQk(QK[i].id, String(CONF[QK[i].k] == null ? '' : CONF[QK[i].k]) === QK[i].on);
  }
  function qkClick(id) {
    var d = qkDef(id);
    if (!d) return;
    if (id === 'limit') {
      var on = (CONF.LIMIT_MODE || 'basic') !== 'off';
      paintQk('limit', !on);
      api('mode_set ' + (on ? 'off' : 'basic')).then(function (out) {
        if (isErr(out)) throw new Error(out);
        invalidate(['LIMIT_MODE', 'AUX_ENABLED', 'SCENE_ENABLED']);
        toast(on ? '已停止限频，频率交还系统' : '已恢复限频，守护正在启动');
        setTimeout(homeLoad, 1200);
      }).catch(function (e) {
        paintQk('limit', on);
        toast('切换失败：' + errText(e), true);
      });
      return;
    }
    var cur = String(CONF[d.k] == null ? '' : CONF[d.k]), next = cur === d.on ? d.off : d.on;
    paintQk(id, next === d.on);
    confSet(d.k, next, function (ok, err) {
      if (ok) return;
      paintQk(id, cur === d.on);
      toast(errText(err), true);
    });
  }
  function renderBig() {
    var host = $('pd-hm-big'), cells = [['CPU_PCT_BIG', '大核封顶'], ['CPU_PCT_MID', '中核封顶'], ['CPU_PCT_LITTLE', '小核封顶']];
    if (!host) return;
    var h = '', i;
    for (i = 0; i < cells.length; i++) {
      var v = trim(CONF[cells[i][0]]);
      h += '<button class="bx" type="button"><b>' + (v === '' ? '—' : esc(v) + '%') + '</b><span>' + cells[i][1] + '</span></button>';
    }
    host.innerHTML = h;
    var bs = host.querySelectorAll('.bx');
    for (i = 0; i < bs.length; i++) bs[i].onclick = function () { go('cap'); };
  }
  function ageTxt(age) {
    if (age == null || isNaN(Number(age))) return '—';
    var a = Number(age);
    return a > 10 ? ('数据过期（' + a + ' 秒未更新）') : (a + ' 秒前');
  }
  function kvLine(k, v) { return '<div class="kv"><span>' + esc(k) + '</span><b>' + esc(v) + '</b></div>'; }
  function renderHome() {
    var host = $('pd-hm-st');
    if (!host) return;
    var m = MON || {}, st = ST || {};
    var eng = m.engine || st.engine || CONF.ENGINE || '';
    var mode = m.limit_mode || CONF.LIMIT_MODE || '';
    var alive = m.alive != null ? m.alive : st.alive;
    var fg = m.fg || st.game_pkg || '';
    var temp = (m.temp && m.temp.cpu) ? m.temp.cpu : 0;
    var age = m.age_s != null ? m.age_s : null;
    var modeTxt = { off: '关闭', basic: '基础', advanced: '进阶', scene: '频率接管' }[mode] || trim(mode) || '—';
    var engTxt = eng === 'bin' ? '二进制（bin）' : (eng === 'sh' ? '脚本（sh）' : '—');
    var h = '<div class="ch">运行状态</div>';
    h += kvLine('运行引擎', engTxt) + kvLine('限频模式', modeTxt);
    h += kvLine('守护进程', alive == null ? '—' : (Number(alive) ? '运行中' : '未运行'));
    h += kvLine('前台应用', fg ? fg : '—') + kvLine('CPU 温度', numOk(temp) ? temp + ' ℃' : '—');
    h += kvLine('数据年龄', ageTxt(age));
    host.innerHTML = h;
  }
  function homeLoad() {
    if (!MOD) { syncQuick(); renderBig(); return; }
    confEnsure(['CPU_PCT_BIG', 'CPU_PCT_MID', 'CPU_PCT_LITTLE', 'LIMIT_MODE', 'ENGINE', 'GAME_TAKEOVER',
      'AUX_ENABLED', 'PROFILE_SELF_CALIBRATE'], function () {
      renderBig();
      syncQuick();
      applyCaps();
      var v = $('pd-hm-ver');
      if (v) v.textContent = VER ? 'v' + VER : '';
    });
    api('monitor').then(function (out) {
      var s = parseJson(out);
      if (!s) throw new Error('monitor 无数据');
      MON = s;
      MONERR = '';
      renderHome();
    }).catch(function () {
      api('status').then(function (out) {
        var s = parseJson(out);
        if (s) { ST = s; MON = null; renderHome(); }
      }).catch(function () { renderHome(); });
    });
  }

  /* ── 功能（二级菜单 9 项） ── */
  function buildFunc() {
    var h = pgEl('func');
    if (!h) return;
    var items = [
      ['cap', '限频总控', '日用封顶、运行引擎、采样节奏'],
      ['aux', '辅助调速器', '按负载与温度动态加减档'],
      ['learn', '智能学习', '自校准甜点百分比'],
      ['scene', '场景限频', '按前台应用类型给不同封顶'],
      ['fas', '游戏 FAS', '按实测帧率闭环调频'],
      ['fg', '前台侦测', '前台应用判定规则与名单'],
      ['baseline', '内核基线', '开机基线表与调速器参数'],
      ['logs', '记录 / 日志', '运行日志与事件筛选'],
      ['apps', '应用名单', '游戏名单的增删']
    ];
    var html = '<div class="pg-hd"><b>功能</b><span class="ver">二级菜单</span></div>';
    for (var i = 0; i < items.length; i++) {
      html += '<button class="tile" type="button" data-p="' + items[i][0] + '">'
        + '<span class="n">' + (i + 1) + '</span>'
        + '<span class="tx"><b>' + items[i][1] + '</b><span>' + items[i][2] + '</span></span>'
        + '<span class="ar">›</span></button>';
    }
    h.innerHTML = html;
    var bs = h.querySelectorAll('.tile');
    for (var j = 0; j < bs.length; j++) {
      (function (b) { b.onclick = function () { go(b.getAttribute('data-p')); }; })(bs[j]);
    }
  }

  /* ── 监控页：进入即刷、2 秒轮询、离开即停 ── */
  function buildMonitor() {
    var h = pgEl('monitor');
    if (!h) return;
    h.innerHTML = '<div class="pg-hd"><b>智能监控</b><span class="ver" id="pd-m-age">—</span></div>'
      + '<div class="badges" id="pd-m-bd"></div>'
      + '<div id="pd-m-num">'
      + '<div class="c"><div class="ch">CPU 簇<span class="tag" id="pd-m-temp">—</span></div><div id="pd-m-cpu"></div></div>'
      + '<div class="c"><div class="ch">学习</div><div id="pd-m-learn"></div></div>'
      + '<div class="c"><div class="ch">负载 / 帧率</div><div id="pd-m-load"></div></div>'
      + '<div class="c"><div class="ch">GPU</div><div id="pd-m-gpu"></div></div></div>'
      + '<div class="c"><div class="ch">最近事件</div><div id="pd-m-ev"></div></div>';
  }
  function monLeave() {
    if (window.__pdMonTimer) clearInterval(window.__pdMonTimer);
    window.__pdMonTimer = null;
  }
  function monEnter() {
    monLeave();
    monTick();
    window.__pdMonTimer = setInterval(monTick, 2000);
  }
  function monFail(msg) {
    MON = null;
    MONERR = msg || 'monitor 不可用';
    renderMon();
    api('status').then(function (out) {
      var s = parseJson(out);
      if (s) { ST = s; renderMon(); }
    }).catch(function () {});
  }
  function monTick() {
    if (CUR !== 'monitor' || document.hidden) { monLeave(); return; }
    api('monitor').then(function (out) {
      var s = parseJson(out);
      if (!s) { monFail(isErr(out) ? errText(out) : 'monitor 返回无法解析'); return; }
      if (s.alive == null && s.age_s == null && !s.cpu && !s.ts) { monFail('monitor 契约字段缺失'); return; }
      MON = s;
      MONERR = '';
      renderMon();
    }).catch(function (e) { monFail(errText(e)); });
  }
  function badges(s, stale) {
    var eng = s.engine === 'sh' ? '脚本引擎' : (s.engine === 'bin' ? '二进制引擎' : '引擎未知');
    // 「接管」有两个含义，别混：state=game 是游戏态；limit_mode=scene 是频率接管
    var mode = s.state === 'game' ? '游戏态' : '限频中';
    if (s.limit_mode === 'scene') mode = s.state === 'game' ? '游戏态 · 频率接管待命' : '频率接管中';
    if (s.limit_mode === 'off') mode = '已关闭';
    var alive = Number(s.alive || 0) ? 1 : 0;
    var h = '<span class="bd ac">' + esc(eng) + '</span>';
    h += '<span class="bd' + (s.state === 'game' ? ' ac' : '') + '">' + esc(mode) + '</span>';
    h += '<span class="bd ' + (alive ? 'ok' : 'no') + '">' + (alive ? '运行中' : '未运行') + '</span>';
    if (s.game_pkg) h += '<span class="bd ac">游戏 ' + esc(s.game_pkg) + '</span>';
    if (s.fg) h += '<span class="bd">前台 ' + esc(s.fg) + '</span>';
    if (numOk(s.band_pct)) h += '<span class="bd">甜点 ' + esc(s.band_pct) + '%</span>';
    if (String(s.takeover) === '1') h += '<span class="bd ac">接管中</span>';
    if (s.min_lock) h += '<span class="bd">min 锁定 ' + esc(s.min_lock) + '</span>';
    if (s.screen) h += '<span class="bd">屏幕 ' + esc(s.screen) + '</span>';
    if (stale) h += '<span class="bd no">数据不可用</span>';
    return h;
  }
  function cpuCard(s, stale) {
    var arr = (s.cpu && s.cpu.length) ? s.cpu : [], h = '';
    if (!arr.length) return '<div class="hint">未取到簇信息</div>';
    for (var i = 0; i < arr.length; i++) {
      var c = arr[i] || {}, hw = Number(c.hw || c.max || 0);
      var okCur = numOk(c.cur) && !stale, okMax = numOk(c.max) && !stale;
      var left = pctw(c.min, hw), right = pctw(c.max, hw), pos = pctw(c.cur, hw);
      h += '<div class="cl"><div class="cl-h"><b>' + esc(c.pol || '簇') + '</b>'
        + '<span class="cg">(' + esc(c.cpus || '—') + ')</span>'
        + '<span class="cf">' + (okCur ? (mhz(c.cur) / 1000).toFixed(2) : '—') + ' / '
        + (okMax ? (mhz(c.max) / 1000).toFixed(2) : '—') + ' GHz</span></div>'
        + '<div class="bar"><i style="left:' + left.toFixed(1) + '%;width:' + Math.max(0, right - left).toFixed(1) + '%"></i>'
        + '<u style="left:' + pos.toFixed(1) + '%"></u></div></div>';
    }
    return h;
  }
  function renderMon() {
    var num = $('pd-m-num');
    if (!num) return;
    var s = MON || {}, stale = false, why = '', note = $('pd-m-note');
    if (!MON) { stale = true; why = MONERR || '监控接口未就绪'; }
    else {
      var alive = Number(s.alive == null ? 1 : s.alive);
      var age = s.age_s != null ? Number(s.age_s) : (s.ts ? Math.round(Date.now() / 1000 - Number(s.ts)) : null);
      if (alive === 0) { stale = true; why = '引擎未运行'; }
      else if (age != null && age > 10) { stale = true; why = '数据 ' + age + ' 秒未更新'; }
    }
    $('pd-m-bd').innerHTML = MON ? badges(s, stale) : '<span class="bd no">监控接口不可用</span>';
    var ageEl = $('pd-m-age');
    if (ageEl) {
      ageEl.textContent = (MON && s.age_s != null) ? (s.age_s + ' 秒前更新')
        : ((MON && s.ts) ? Math.max(0, Math.round(Date.now() / 1000 - Number(s.ts))) + ' 秒前更新' : '—');
    }
    num.className = stale ? 'stale' : '';
    if (stale) {
      if (!note) {
        note = document.createElement('div');
        note.id = 'pd-m-note';
        note.className = 'stale-note';
        num.insertBefore(note, num.firstChild);
      }
      note.innerHTML = '数据过期 / 引擎未运行<em>' + esc(why) + '</em>';
    } else if (note && note.parentNode) { note.parentNode.removeChild(note); }
    $('pd-m-temp').textContent = (!stale && numOk(s.temp && s.temp.cpu)) ? s.temp.cpu + ' ℃' : '—';
    $('pd-m-cpu').innerHTML = MON ? cpuCard(s, stale) : '<div class="hint">' + esc(MONERR || '监控接口未就绪') + '</div>';
    var l = (MON && s.learn) || {};
    $('pd-m-learn').innerHTML =
      '<div class="kv"><span>甜点封顶</span><b>' + esc((!stale && numOk(l.pct)) ? l.pct + '%' : '—') + '</b></div>'
      + '<div class="kv"><span>上调次数</span><b>' + esc((!stale && l.ups != null) ? l.ups : '—') + '</b></div>'
      + '<div class="kv"><span>下调次数</span><b>' + esc((!stale && l.downs != null) ? l.downs : '—') + '</b></div>';
    var lo = (MON && s.load) || {};
    $('pd-m-load').innerHTML =
      '<div class="kv"><span>系统负载</span><b>' + esc((!stale && lo.sys != null) ? Number(lo.sys).toFixed(2) : '—') + '</b></div>'
      + '<div class="kv"><span>实测帧率</span><b>' + esc((!stale && numOk(lo.fps)) ? Number(lo.fps).toFixed(1) : '—') + '</b></div>'
      + '<div class="kv"><span>GPU 利用率</span><b>' + esc((!stale && lo.util != null) ? Math.round(Number(lo.util) * 100) + '%' : '—') + '</b></div>';
    var g = (MON && s.gpu) || {};
    $('pd-m-gpu').innerHTML =
      '<div class="kv"><span>当前频率</span><b>' + esc((!stale && numOk(g.cur)) ? gpuMhz(g.cur) + ' MHz' : '—') + '</b></div>'
      + '<div class="kv"><span>上限</span><b>' + esc((!stale && numOk(g.max)) ? gpuMhz(g.max) + ' MHz' : '—') + '</b></div>';
    var list = (MON && s.events) || [], ev = $('pd-m-ev'), h = '';
    if (!list.length) ev.innerHTML = '<div class="hint">' + (MON ? '暂无事件' : '监控接口未就绪，事件不可用') + '</div>';
    else {
      for (var i = 0; i < list.length && i < 10; i++) h += '<div class="li">' + esc(list[i]) + '</div>';
      ev.innerHTML = h;
    }
  }
  function loadLearn() {
    var pct = $('pd-lr-pct'), up = $('pd-lr-up'), dn = $('pd-lr-dn'), at = $('pd-lr-at');
    if (!pct) return;
    api('monitor').then(function (out) {
      var s = parseJson(out);
      if (!s) throw new Error('无数据');
      var stale = Number(s.alive == null ? 1 : s.alive) === 0 || (s.age_s != null && Number(s.age_s) > 10);
      var l = s.learn || {};
      pct.textContent = (!stale && numOk(l.pct)) ? l.pct + '%' : '—';
      up.textContent = (!stale && l.ups != null) ? l.ups : '—';
      dn.textContent = (!stale && l.downs != null) ? l.downs : '—';
      if (at) at.textContent = s.age_s != null ? s.age_s + ' 秒前' : '—';
    }).catch(function () {
      pct.textContent = '—';
      up.textContent = '—';
      dn.textContent = '—';
      if (at) at.textContent = '监控接口未就绪';
    });
  }

  /* ── 关于 ── */
  function buildAbout() {
    var h = pgEl('about');
    if (!h) return;
    h.innerHTML = '<div class="pg-hd"><b>关于</b><span class="ver" id="pd-ab-ver"></span></div>'
      + '<div class="c" id="pd-ab-meta"><div class="ch">模块信息</div><div class="hint">读取中…</div></div>'
      + '<div class="c"><div class="ch">操作</div><div id="pd-ab-act"></div></div>'
      + '<div class="hint">选择「打开原版界面」后左下角会出现「新版界面」按钮，点一下即可回到这里。</div>';
    buildAboutAct();
  }
  function buildAboutAct() {
    var host = $('pd-ab-act');
    if (!host || host.getAttribute('data-b')) return;
    host.setAttribute('data-b', '1');
    var items = [
      ['重启守护进程', '重新拉起 powerd，约 5~15 秒不施加限频', doRestart],
      ['停止限频', '停止守护并把频率还原为系统默认', doStop],
      ['检查配置备份', '升级后包内配置保存在 powerd.conf.bak', doBak],
      ['还原为包内配置', '用 .bak 覆盖当前配置，当前配置另存 .prev', doRestore],
      ['打开原版界面（高级）', '隐藏新界面，改用打包的 React 界面', doOrig]
    ];
    var h = '';
    for (var i = 0; i < items.length; i++) {
      h += '<div class="r"><div class="lb"><b>' + items[i][0] + '</b><span class="ds">' + items[i][1] + '</span></div>'
        + '<button class="lnk" type="button" data-i="' + i + '">执行</button></div>';
    }
    host.innerHTML = h;
    var bs = host.querySelectorAll('.lnk');
    for (var j = 0; j < bs.length; j++) {
      (function (b) { b.onclick = function () { items[Number(b.getAttribute('data-i'))][2](); }; })(bs[j]);
    }
  }
  function renderAbout() {
    var host = $('pd-ab-meta'), ve = $('pd-ab-ver');
    if (!host) return;
    if (ve) ve.textContent = VER ? 'v' + VER : '';
    var h = '<div class="ch">模块信息</div>'
      + kvLine('版本', VER || '—') + kvLine('作者', ABOUT.author || '—')
      + kvLine('运行引擎', ENGINE === 'sh' ? '脚本（sh）' : '二进制（bin）')
      + kvLine('SoC', (ST && ST.soc) || '—') + kvLine('模块路径', MOD || '—')
      + kvLine('前台应用', (ST && ST.game_pkg) || '—');
    if (ABOUT.description) h += '<div class="hint">' + esc(ABOUT.description) + '</div>';
    host.innerHTML = h;
  }
  function aboutLoad() {
    renderAbout();
    api('about').then(function (out) {
      var txt = String(out || ''), prop = txt.split('---PROP---')[1] || '', map = {};
      prop = prop.split('---CHANGELOG---')[0];
      var lines = prop.split('\n');
      for (var i = 0; i < lines.length; i++) {
        var p = lines[i].indexOf('=');
        if (p > 0) map[trim(lines[i].slice(0, p))] = trim(lines[i].slice(p + 1));
      }
      ABOUT = map;
      VER = map.version || VER;
      renderAbout();
    }).catch(function (e) {
      var host = $('pd-ab-meta');
      if (host) host.innerHTML = '<div class="ch">模块信息</div><div class="hint">读取失败：' + esc(errText(e)) + '</div>';
    });
    engineLoad();
    api('status').then(function (out) {
      var s = parseJson(out);
      if (s) { ST = s; renderAbout(); }
    }).catch(function () {});
  }
  function doRestart() {
    if (!confirm('重启守护进程？约 5~15 秒内不施加限频。')) return;
    api('restart').then(function (out) {
      if (isErr(out)) throw new Error(out);
      toast('已触发重启，稍后自动刷新');
      setTimeout(homeLoad, 3000);
    }).catch(function (e) { toast('重启失败：' + errText(e), true); });
  }
  function doStop() {
    if (!confirm('停止限频并把频率还原为系统默认？')) return;
    api('mode_set off').then(function (out) {
      if (isErr(out)) throw new Error(out);
      invalidate(['LIMIT_MODE', 'AUX_ENABLED', 'SCENE_ENABLED']);
      toast('已停止限频');
      setTimeout(homeLoad, 1200);
    }).catch(function (e) { toast('停止失败：' + errText(e), true); });
  }
  function doBak() {
    api('conf_bak').then(function (out) {
      toast(trim(out) === 'yes' ? '存在 powerd.conf.bak，可以还原' : '没有 powerd.conf.bak（未升级过或已还原）');
    }).catch(function (e) { toast('检查失败：' + errText(e), true); });
  }
  function doRestore() {
    if (!confirm('用 powerd.conf.bak 覆盖当前配置并重启守护？\n当前配置会另存为 powerd.conf.prev')) return;
    api('conf_restore').then(function (out) {
      if (isErr(out)) throw new Error(out);
      invalidate(['LIMIT_MODE', 'ENGINE']);
      toast('已还原，正在重启守护');
      return api('restart');
    }).then(function () { setTimeout(homeLoad, 2500); })
      .catch(function (e) { toast('还原失败：' + errText(e), true); });
  }
  function doOrig() {
    try { localStorage.setItem('pd_ui_orig', '1'); } catch (e) {}
    var sh = $('pd-shell');
    if (sh) sh.style.display = 'none';
    ensureBackPill();
  }

  /* ── 记录 / 日志 ── */
  var LOGCATS = [['all', '全部'], ['aux', '自适应'], ['cap', '限频'], ['fas', 'FAS'], ['err', '错误']];
  function buildLogs() {
    var h = pgEl('logs'), seg = '';
    if (!h) return;
    for (var i = 0; i < LOGCATS.length; i++) {
      seg += '<button type="button" data-f="' + LOGCATS[i][0] + '"' + (i === 0 ? ' class="on"' : '') + '>'
        + LOGCATS[i][1] + '</button>';
    }
    h.innerHTML = '<div class="subhd"><button class="back" type="button">‹</button><b>记录 / 日志</b>'
      + '<button class="lnk" type="button" id="pd-lg-re" style="margin-left:auto">刷新</button></div>'
      + '<div class="sub"><div class="c"><div class="ch">筛选</div><div class="sg" id="pd-lg-seg">' + seg + '</div></div>'
      + '<div class="c"><div class="ch">日志尾部（log 200）</div><div class="log" id="pd-lg-txt">读取中…</div></div>'
      + '<div class="c" id="pd-lg-ev" style="display:none"><div class="ch">事件（events）</div><div id="pd-lg-evl"></div></div></div>';
    h.querySelector('.back').onclick = back1;
    $('pd-lg-re').onclick = logLoad;
    var bs = h.querySelectorAll('#pd-lg-seg button');
    for (var j = 0; j < bs.length; j++) {
      (function (b) {
        b.onclick = function () {
          LOGF = b.getAttribute('data-f');
          var all = h.querySelectorAll('#pd-lg-seg button');
          for (var k = 0; k < all.length; k++) all[k].className = all[k] === b ? 'on' : '';
          paintLog();
        };
      })(bs[j]);
    }
  }
  function logMatch(line, f) {
    if (f === 'all') return true;
    var t = line.toLowerCase();
    if (f === 'err') return t.indexOf('err') >= 0 || t.indexOf('warn') >= 0 || line.indexOf('失败') >= 0 || line.indexOf('错误') >= 0;
    if (f === 'fas') return t.indexOf('fas') >= 0 || t.indexOf('fps') >= 0 || line.indexOf('帧') >= 0;
    if (f === 'cap') return t.indexOf('cap') >= 0 || t.indexOf('clamp') >= 0 || line.indexOf('限频') >= 0 || line.indexOf('封顶') >= 0;
    if (f === 'aux') return t.indexOf('aux') >= 0 || line.indexOf('自适应') >= 0 || line.indexOf('甜点') >= 0 || line.indexOf('学习') >= 0;
    return true;
  }
  function paintLog() {
    var box = $('pd-lg-txt');
    if (!box) return;
    var lines = LOGTEXT.split('\n'), out = [];
    for (var i = 0; i < lines.length; i++) if (lines[i] !== '' && logMatch(lines[i], LOGF)) out.push(lines[i]);
    box.textContent = out.length ? out.join('\n') : (LOGTEXT ? '该筛选下没有匹配行' : '暂无日志');
  }
  function logLoad() {
    var box = $('pd-lg-txt');
    if (!box) return;
    box.textContent = '读取中…';
    api('log 200').then(function (out) { LOGTEXT = String(out || ''); paintLog(); })
      .catch(function (e) { LOGTEXT = ''; box.textContent = '读取失败：' + errText(e); });
    api('events 30').then(function (out) {
      var wrap = $('pd-lg-ev'), list = $('pd-lg-evl');
      if (!wrap || !list) return;
      var t = trim(out), arr = isErr(t) ? null : parseJson(t);
      if (!arr || !arr.length) { wrap.style.display = 'none'; return; }
      var h = '';
      for (var i = 0; i < arr.length; i++) h += '<div class="li">' + esc(arr[i]) + '</div>';
      list.innerHTML = h;
      wrap.style.display = '';
    }).catch(function () {
      var wrap = $('pd-lg-ev');
      if (wrap) wrap.style.display = 'none';
    });
  }

  /* ── 应用名单（games.txt） ── */
  function buildApps() {
    var h = pgEl('apps');
    if (!h) return;
    h.innerHTML = '<div class="subhd"><button class="back" type="button">‹</button><b>应用名单</b></div>'
      + '<div class="sub"><div class="c"><div class="ch">添加</div><div class="r">'
      + '<input class="ti" id="pd-ap-in" type="text" placeholder="包名，如 com.miHoYo.Yuanshen">'
      + '<button class="lnk" type="button" id="pd-ap-add">添加</button></div></div>'
      + '<div class="c"><div class="ch">游戏名单<span class="tag" id="pd-ap-n">—</span></div>'
      + '<div id="pd-ap-list"><div class="hint">读取中…</div></div></div></div>';
    h.querySelector('.back').onclick = back1;
    $('pd-ap-add').onclick = function () { gamesAdd(trim($('pd-ap-in').value)); };
  }
  function gamesAdd(pkg) {
    if (!pkg) { toast('包名不能为空', true); return; }
    api('games_add ' + shq(pkg)).then(function (out) {
      if (isErr(out)) throw new Error(out);
      var inp = $('pd-ap-in');
      if (inp) inp.value = '';
      toast('已加入：' + pkg);
      appsLoad();
    }).catch(function (e) { toast('添加失败：' + errText(e), true); });
  }
  function gamesDel(pkg) {
    api('games_del ' + shq(pkg)).then(function (out) {
      if (isErr(out)) throw new Error(out);
      toast('已删除：' + pkg);
      appsLoad();
    }).catch(function (e) { toast('删除失败：' + errText(e), true); });
  }
  function listCard(host, arr, del) {
    if (!arr.length) { host.innerHTML = '<div class="hint">清单为空</div>'; return; }
    var h = '';
    for (var i = 0; i < arr.length; i++) {
      h += '<div class="li"><span class="pk">' + esc(arr[i]) + '</span>'
        + '<button class="lnk" type="button" data-p="' + esc(arr[i]) + '">删除</button></div>';
    }
    host.innerHTML = h;
    var bs = host.querySelectorAll('.lnk');
    for (var j = 0; j < bs.length; j++) {
      (function (b) { b.onclick = function () { del(b.getAttribute('data-p')); }; })(bs[j]);
    }
  }
  function appsLoad() {
    var host = $('pd-ap-list');
    if (!host) return;
    host.innerHTML = '<div class="hint">读取中…</div>';
    api('games_list').then(function (out) {
      var lines = String(out || '').split('\n'), list = [];
      for (var i = 0; i < lines.length; i++) {
        var t = trim(lines[i]);
        if (t && t.indexOf('ERR:') !== 0) list.push(t);
      }
      $('pd-ap-n').textContent = list.length ? list.length + ' 项' : '空';
      listCard(host, list, gamesDel);
    }).catch(function (e) {
      host.innerHTML = '<div class="hint">读取失败：' + esc(errText(e)) + '</div>';
    });
  }

  /* ── 三级页：场景包名清单（scene_pkgs_get / scene_pkg_add / scene_pkg_del） ── */
  function buildSpk() {
    var h = pgEl('spk');
    if (!h) return;
    h.innerHTML = '<div class="subhd"><button class="back" type="button">‹</button><b id="pd-spk-t">场景包名</b></div>'
      + '<div class="hd-d">归入该场景的包名命中后按对应封顶限频。</div>'
      + '<div class="sub"><div class="c"><div class="ch">添加</div><div class="r">'
      + '<input class="ti" id="pd-spk-in" type="text" placeholder="包名，如 com.example.app">'
      + '<button class="lnk" type="button" id="pd-spk-add">添加</button></div></div>'
      + '<div class="c"><div class="ch">当前清单<span class="tag" id="pd-spk-n">—</span></div>'
      + '<div id="pd-spk-list"><div class="hint">读取中…</div></div></div></div>';
    h.querySelector('.back').onclick = function () { go('scene'); };
    $('pd-spk-add').onclick = function () { spkAdd(trim($('pd-spk-in').value)); };
  }
  function spkAdd(pkg) {
    if (!pkg) { toast('包名不能为空', true); return; }
    api('scene_pkg_add ' + SPK.kind + ' ' + shq(pkg)).then(function (out) {
      if (isErr(out)) throw new Error(out);
      var inp = $('pd-spk-in');
      if (inp) inp.value = '';
      toast('已加入：' + pkg);
      spkLoad();
    }).catch(function (e) { toast('添加失败：' + errText(e), true); });
  }
  function spkDel(pkg) {
    api('scene_pkg_del ' + SPK.kind + ' ' + shq(pkg)).then(function (out) {
      if (isErr(out)) throw new Error(out);
      toast('已删除：' + pkg);
      spkLoad();
    }).catch(function (e) { toast('删除失败：' + errText(e), true); });
  }
  function spkLoad() {
    var host = $('pd-spk-list'), t = $('pd-spk-t');
    if (!host) return;
    if (t) t.textContent = (KMAP[SPK.kind] || '场景') + ' 包名清单';
    host.innerHTML = '<div class="hint">读取中…</div>';
    api('scene_pkgs_get').then(function (out) {
      var o = parseJson(out);
      if (!o) throw new Error('无法解析');
      SPKLIST = splitList(o[SPK.kind] || '');
      var n = $('pd-spk-n');
      if (n) n.textContent = SPKLIST.length ? SPKLIST.length + ' 项' : '空';
      listCard(host, SPKLIST, spkDel);
    }).catch(function (e) {
      host.innerHTML = '<div class="hint">读取失败：' + esc(errText(e)) + '</div>';
    });
  }

  /* ── 三级页：前台侦测包名列表（FG_IGNORE_PKGS / FG_IME_PKGS） ── */
  function pkgsPage(p) {
    var h = pgEl(p);
    if (!h) return;
    var title = p === 'pkgs-ime' ? '输入法包名' : '忽略的包名';
    h.innerHTML = '<div class="subhd"><button class="back" type="button">‹</button><b>' + title + '</b></div>'
      + '<div class="sub"><div class="c"><div class="ch">添加</div><div class="r">'
      + '<input class="ti" id="pd-' + p + '-in" type="text" placeholder="包名，如 com.example.app">'
      + '<button class="lnk" type="button" id="pd-' + p + '-add">添加</button></div></div>'
      + '<div class="c"><div class="ch">当前清单<span class="tag" id="pd-' + p + '-n">—</span></div>'
      + '<div id="pd-' + p + '-list"><div class="hint">读取中…</div></div></div></div>';
    h.querySelector('.back').onclick = function () { go('fg'); };
    $('pd-' + p + '-add').onclick = function () {
      var key = p === 'pkgs-ime' ? 'FG_IME_PKGS' : 'FG_IGNORE_PKGS';
      pkgsSet(p, key, splitList(CONF[key]).concat([trim($('pd-' + p + '-in').value)]));
    };
  }
  function pkgsSet(p, key, list) {
    var clean = [], seen = {}, i;
    for (i = 0; i < list.length; i++) {
      var v = trim(list[i]);
      if (!v || seen[v]) continue;
      seen[v] = 1;
      clean.push(v);
    }
    confSet(key, clean.join(' '), function (ok, err) {
      if (!ok) { toast('写入失败：' + errText(err), true); return; }
      var inp = $('pd-' + p + '-in');
      if (inp) inp.value = '';
      pkgsLoad(p);
    });
  }
  function pkgsLoad(p) {
    var key = p === 'pkgs-ime' ? 'FG_IME_PKGS' : 'FG_IGNORE_PKGS';
    var host = $('pd-' + p + '-list');
    if (!host) return;
    host.innerHTML = '<div class="hint">读取中…</div>';
    confEnsure([key], function () {
      PKV = splitList(CONF[key]);
      var n = $('pd-' + p + '-n');
      if (n) n.textContent = PKV.length ? PKV.length + ' 项' : '空';
      listCard(host, PKV, function (pkg) {
        var keep = [], cur = splitList(CONF[key]);
        for (var i = 0; i < cur.length; i++) if (cur[i] !== pkg) keep.push(cur[i]);
        pkgsSet(p, key, keep);
      });
    });
  }

  /* ── 二级页表单 ── */
  function buildForm(p) {
    var def = DEF[p], host = pgEl(p), html = '';
    if (!def || !host) return;
    html = '<div class="subhd"><button class="back" type="button">‹</button><b>' + esc(def.t) + '</b></div>';
    if (def.d) html += '<div class="hd-d">' + esc(def.d) + '</div>';
    html += '<div class="sub" id="pd-fm-' + p + '"></div>';
    host.innerHTML = html;
    host.querySelector('.back').onclick = back1;
    var wrap = $('pd-fm-' + p);
    GRP[p] = [];
    for (var i = 0; i < def.g.length; i++) {
      var grp = def.g[i], card = document.createElement('div'), ch = document.createElement('div');
      card.className = 'c';
      ch.className = 'ch';
      ch.textContent = grp.h;
      card.appendChild(ch);
      for (var j = 0; j < grp.it.length; j++) card.appendChild(mkCtl(grp.it[j]));
      wrap.appendChild(card);
      GRP[p].push({ card: card, when: grp.when });
    }
    if (def.extra) def.extra(wrap);
  }
  function defKeys(def) {
    var keys = [];
    for (var i = 0; i < def.g.length; i++) {
      for (var j = 0; j < def.g[i].it.length; j++) keys.push(def.g[i].it[j].k);
    }
    return keys;
  }
  function fillForm(p) {
    var def = DEF[p];
    if (!def) return;
    for (var i = 0; i < def.g.length; i++) {
      var its = def.g[i].it;
      for (var j = 0; j < its.length; j++) {
        var c = CTL[its[j].k];
        if (c && c.set) c.set(CONF[its[j].k]);
      }
    }
    applyCond(p);
    applyCaps();
  }
  function applyCond(p) {
    var list = GRP[p] || [];
    for (var i = 0; i < list.length; i++) {
      var g = list[i], on = false;
      if (!g.when) continue;
      try { on = !!g.when(); } catch (e) { on = false; }
      g.card.style.display = on ? '' : 'none';
    }
  }
  function loadForm(p) {
    var def = DEF[p];
    if (!def) return;
    if (!MOD) { fillForm(p); return; }
    confEnsure(defKeys(def), function () {
      fillForm(p);
      if (def.after) def.after();
    });
  }

  /* ── 引擎 / 场景计数 ── */
  function engineLoad() {
    return api('engine_get').then(function (out) {
      var o = parseJson(out);
      if (o && o.engine) { ENGINE = o.engine === 'sh' ? 'sh' : 'bin'; applyCaps(); }
    }).catch(function () {});
  }
  DEF.scene.after = function () {
    api('scene_pkgs_get').then(function (out) {
      var o = parseJson(out);
      if (!o) return;
      for (var i = 0; i < KINDS.length; i++) {
        var b = $('pd-sck-' + KINDS[i][0]);
        if (!b) continue;
        var n = splitList(o[KINDS[i][0]] || '').length;
        b.textContent = n ? (n + ' 项 ›') : '未设置 ›';
      }
    }).catch(function () {});
  };

  /* ── 路由：tab 直切，二级页返回 func，三级页返回各自父页 ── */
  function syncTabs(p) {
    var bs = document.querySelectorAll('#pd-tabbar button'), isTab = false, i;
    for (i = 0; i < TABS.length; i++) if (TABS[i][0] === p) isTab = true;
    for (i = 0; i < bs.length; i++) {
      var d = bs[i].getAttribute('data-p');
      bs[i].className = (isTab ? d === p : d === 'func') ? 'on' : '';
    }
  }
  function build(p) {
    if (BUILT[p]) return;
    BUILT[p] = 1;
    if (p === 'home') buildHome();
    else if (p === 'func') buildFunc();
    else if (p === 'monitor') buildMonitor();
    else if (p === 'about') buildAbout();
    else if (p === 'logs') buildLogs();
    else if (p === 'apps') buildApps();
    else if (p === 'spk') buildSpk();
    else if (p === 'pkgs-ignore' || p === 'pkgs-ime') pkgsPage(p);
    else buildForm(p);
  }
  function enter(p, opt) {
    opt = opt || {};
    if (p === 'home') homeLoad();
    else if (p === 'monitor') monEnter();
    else if (p === 'about') aboutLoad();
    else if (p === 'logs') logLoad();
    else if (p === 'apps') appsLoad();
    else if (p === 'spk') { if (opt.kind) SPK.kind = opt.kind; spkLoad(); }
    else if (p === 'pkgs-ignore' || p === 'pkgs-ime') pkgsLoad(p);
    else if (p !== 'func') loadForm(p);
  }
  function go(p, opt) {
    var el = pgEl(p);
    if (!el) return;
    if (p !== 'monitor') monLeave();
    build(p);
    var list = document.querySelectorAll('#pd-shell .pd-pg');
    for (var i = 0; i < list.length; i++) list[i].className = 'pd-pg';
    el = pgEl(p);
    if (!el) return;
    el.className = 'pd-pg on';
    var changed = CUR !== p;
    CUR = p;
    syncTabs(p);
    if (changed) el.scrollTop = 0;
    enter(p, opt || {});
  }
  function back1() { go(PARENT[CUR] || 'func'); }
  // 调试钩子：控制台/自动化里 __pdGo('monitor') 强制切页
  window.__pdGo = function (p, opt) { go(p, opt || {}); };
  window.__pdCur = function () { return CUR; };

  function resolveMod() {
    exec('for d in /data/adb/modules/*; do [ -f "$d/module.prop" ] && grep -q "^id=powerd_freqcap" "$d/module.prop" && echo "$d"; done')
      .then(function (out) {
        MOD = trim(String(out || '').split('\n')[0]);
        if (!MOD) { toast('未找到模块目录（module.prop id=powerd_freqcap）', true); return; }
        engineLoad();
        enter(CUR || 'home', {});
      })
      .catch(function (e) { toast('执行桥不可用：' + errText(e), true); });
  }
  function boot() {
    if ($('pd-shell')) return;
    shellBuild();
    go('home');
    if (applyOrig()) return;
    resolveMod();
  }
  document.addEventListener('visibilitychange', function () {
    if (document.hidden) monLeave();
    else if (CUR === 'monitor') monEnter();
  });
  window.addEventListener('pagehide', monLeave);
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', boot);
  else boot();
})();
