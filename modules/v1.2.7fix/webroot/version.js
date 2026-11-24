/* 顶栏版本号：从 api.sh about 读取 module.prop 的 version=，不再写死在打包产物里。
 * React 只渲染静态占位「版本 —」，相同文本不会重绘，这里改 textContent 是安全的。
 *
 * 注意（v1.2.2 踩过的坑）：MutationObserver 观察 root 的 childList/subtree 时，
 * 如果在回调里无条件写 textContent，写入本身又会产生 mutation 记录，
 * 于是 回调 → 写 → 再回调 无限循环，把 WebView 渲染线程占满（表现为「连接中…」+ 渲染进程无响应）。
 * 这里做了三重保护：文本相同不写、回调里先比较、回调次数超限直接断开观察。
 */
(function () {
  'use strict';
  var KEY = 'pd_version';
  var fired = 0;

  function target(v) { return '版本 ' + v; }

  function paint(v) {
    if (!v) return;
    var txt = target(v);
    var els = document.querySelectorAll('span.version');
    for (var i = 0; i < els.length; i++) {
      if (els[i].textContent !== txt) els[i].textContent = txt;   // 只在变化时写
    }
  }

  // 统一走 bridge.js：KernelSU / APatch / MMRL / Magisk 兼容壳都能用
  function exec(cmd) {
    if (window.pdExec) return window.pdExec(cmd);
    return Promise.reject(new Error('bridge.js 未加载'));
  }

  var cached = null;
  try { cached = localStorage.getItem(KEY); } catch (e) {}

  var mo = null;
  function stopWatch() { if (mo) { mo.disconnect(); mo = null; } }

  mo = new MutationObserver(function () {
    if (!cached) { stopWatch(); return; }
    if (++fired > 200) { stopWatch(); return; }        // 保险丝：异常情况下不再观察
    var el = document.querySelector('span.version');
    if (!el) return;
    if (el.textContent === target(cached)) return;     // 已是目标文本，绝不重复写
    paint(cached);
  });

  function start() {
    var root = document.getElementById('root') || document.body;
    mo.observe(root, { childList: true, subtree: true });
    paint(cached);
    exec('for d in /data/adb/modules/*; do [ -f "$d/module.prop" ] && grep -q "^id=powerd_freqcap" "$d/module.prop" && { sh "$d/webroot/api.sh" about; break; }; done')
      .then(function (out) {
        var m = out.match(/^version=(.+)$/m);
        if (!m) return;
        cached = m[1].trim();
        try { localStorage.setItem(KEY, cached); } catch (e) {}
        paint(cached);
      })
      .catch(function () {});
  }

  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', start);
  else start();
})();
