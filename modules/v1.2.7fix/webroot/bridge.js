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
