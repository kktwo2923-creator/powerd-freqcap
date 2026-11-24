/* 限频模式面板（精简版）
 * 位置：运行日志卡片之前；「工作原理」卡片挪到页面最底部。
 * 后端：api.sh mode_get / mode_set / apply_async / conf_set
 */
(function () {
  'use strict';
  var MOD = '';
  var busy = false;

  function exec(cmd) {
    if (window.pdExec) return window.pdExec(cmd);
    return Promise.reject(new Error('bridge.js 未加载'));
  }
  function api(cmd) { return exec('sh ' + MOD + '/webroot/api.sh ' + cmd); }

  function resolveMod() {
    return exec('for d in /data/adb/modules/*; do [ -f "$d/module.prop" ] && grep -q "^id=powerd_freqcap" "$d/module.prop" && echo "$d"; done')
      .then(function (out) {
        var line = String(out).trim().split('\n')[0];
        if (line) MOD = line;
      })
      .catch(function () {});
  }

  var CSS = ''
    + '#pd-mode-card{padding:12px 14px}'
    + '#pd-mode-card .pd-h{display:flex;align-items:center;justify-content:space-between;gap:8px}'
    + '#pd-mode-card .pd-t{font-size:14px;font-weight:600}'
    + '#pd-mode-card .pd-s{font-size:11px;opacity:.68}'
    + '#pd-mode-card .pd-seg{display:flex;gap:6px;margin-top:10px}'
    + '#pd-mode-card .pd-seg button{flex:1 1 0;padding:7px 6px;border-radius:10px;font-size:12px;'
    + 'border:1px solid rgba(128,128,128,.32);background:transparent;color:inherit;cursor:pointer}'
    + '#pd-mode-card .pd-seg button.on{background:#0a84ff;border-color:#0a84ff;color:#fff}'
    + '#pd-mode-card .pd-sw-row{display:flex;gap:6px;margin-top:8px}'
    + '#pd-mode-card .pd-sw-row.hide{display:none}'
    + '#pd-mode-card .pd-chip{flex:1 1 0;min-width:0;display:flex;flex-direction:column;'
    + 'align-items:center;justify-content:center;gap:5px;padding:8px 4px;border-radius:10px;'
    + 'background:rgba(128,128,128,.12);font-size:12px;line-height:1.2}'
    + '#pd-mode-card .pd-chip b{font-weight:500;opacity:.85;white-space:nowrap;'
    + 'overflow:visible;text-overflow:clip}'
    + '#pd-mode-card .pd-spin{display:inline-block;width:12px;height:12px;border-radius:50%;'
    + 'border:2px solid rgba(128,128,128,.35);border-top-color:#0a84ff;margin-right:6px;'
    + 'animation:pdspin .8s linear infinite;vertical-align:-2px}'
    + '@keyframes pdspin{to{transform:rotate(360deg)}}'
    + '#pd-mode-card.busy .pd-seg button{opacity:.55;pointer-events:none}'
    + '#pd-mode-card.busy .pd-sw{opacity:.55;pointer-events:none}'
    + '#pd-mode-card .pd-seg button.pending{background:#0a84ff;border-color:#0a84ff;color:#fff}'
    + '#pd-mode-card .pd-seg button.act{background:#0a84ff;border-color:#0a84ff;color:#fff}'
    + '#pd-mode-card .pd-sw{width:34px;height:20px;border-radius:10px;border:0;position:relative;'
    + 'background:rgba(128,128,128,.4);cursor:pointer;flex:0 0 auto;padding:0}'
    + '#pd-mode-card .pd-sw.on{background:#34c759}'
    + '#pd-mode-card .pd-sw i{position:absolute;top:2px;left:2px;width:16px;height:16px;border-radius:50%;'
    + 'background:#fff;transition:left .16s;display:block}'
    + '#pd-mode-card .pd-sw.on i{left:16px}'
    // 运行引擎：与限频模式并列的第二组两段式控件
    + '#pd-mode-card .pd-eng{margin-top:12px;padding-top:12px;border-top:1px solid rgba(128,128,128,.16)}'
    + '#pd-mode-card .pd-eng .pd-eng-h{display:flex;align-items:baseline;gap:8px}'
    + '#pd-mode-card .pd-eng .pd-eng-t{font-size:13px;font-weight:600}'
    + '#pd-mode-card .pd-eng .pd-eng-s{font-size:11px;opacity:.68;flex:1 1 auto;text-align:right}'
    // 引擎按钮**不能复用 .pd-seg**：限频模式的 render/spinState 用 `.pd-seg button`
    // 宽选择器重置 class，会把引擎按钮的 act 一起抹掉（表现为按钮一蓝一白地闪）
    + '#pd-mode-card .pd-eng-seg{display:flex;gap:6px;margin-top:8px}'
    + '#pd-mode-card .pd-eng-seg button{flex:1 1 0;padding:7px 6px;border-radius:10px;font-size:12px;'
    + 'border:1px solid rgba(128,128,128,.32);background:transparent;color:inherit;cursor:pointer}'
    + '#pd-mode-card .pd-eng-seg button.act{background:#0a84ff;border-color:#0a84ff;color:#fff}'
    + '#pd-mode-card .pd-eng-seg button.pending{background:#0a84ff;border-color:#0a84ff;color:#fff}'
    + '#pd-mode-card .pd-eng-seg button.na{opacity:.35;pointer-events:none}'
    + '#pd-mode-card.busy .pd-eng-seg button{opacity:.55;pointer-events:none}';

  function chip(id, label, on) {
    return '<div class="pd-chip"><b>' + label + '</b>'
      + '<button class="pd-sw' + (on ? ' on' : '') + '" id="' + id + '" type="button"><i></i></button></div>';
  }

  var pendingMode = null;   // 正在切换的目标模式
  var pendingAt = 0;

  function render(st) {
    var host = document.getElementById('pd-mode-card');
    if (!host) return;
    var switching = !!st.switching;
    var busy = switching || (pendingMode && (Date.now() - pendingAt) < 15000);
    host.className = 'card' + (busy ? ' busy' : '');

    host.querySelectorAll('.pd-seg button[data-m]').forEach(function (b) {
      var m = b.getAttribute('data-m');
      var on = st.mode === m;
      b.className = on ? 'act' : (busy && pendingMode === m ? 'pending' : '');
    });
    var map = { 'pd-sw-aux': st.aux, 'pd-sw-scene': st.scene };
    Object.keys(map).forEach(function (id) {
      var el = document.getElementById(id);
      if (el) el.className = 'pd-sw' + (map[id] ? ' on' : '');
    });
    // 基础模式就是静态封顶（等价冻结），辅助/场景开关只对进阶模式有意义
    var row = host.querySelector('#pd-sw-row');
    if (row) row.className = 'pd-sw-row' + (st.mode === 'advanced' ? '' : ' hide');
    var s = host.querySelector('.pd-s');
    if (s) {
      var label = ({ basic: '基础', advanced: '进阶', off: '关闭' }[st.mode] || st.mode);
      if (busy) {
        s.innerHTML = '<span class="pd-spin"></span>切换中…';
      } else {
        s.textContent = (st.alive ? '运行中' : '未运行') + ' · ' + label;
      }
    }
  }

  function load() {
    if (!MOD) return;
    api('mode_get').then(function (out) {
      try { render(JSON.parse(String(out).trim())); } catch (e) {}
    }).catch(function () {});
  }

  function spinState(m) {
    var host = document.getElementById('pd-mode-card');
    if (!host) return;
    host.className = 'card busy';
    host.querySelectorAll('.pd-seg button[data-m]').forEach(function (b) {
      b.className = b.getAttribute('data-m') === m ? 'pending' : '';
    });
    var s = host.querySelector('.pd-s');
    if (s) s.innerHTML = '<span class="pd-spin"></span>切换中…';
  }

  function pollUntilSettled(maxMs) {
    var started = Date.now();
    function once() {
      return api('mode_get').then(function (out) {
        var st;
        try { st = JSON.parse(String(out).trim()); } catch (e) { st = null; }
        if (st) {
          render(st);
          if (!st.switching && (Date.now() - started) > 1200) return st;
        }
        if (Date.now() - started > maxMs) return null;
        return new Promise(function (r) { setTimeout(r, 700); }).then(once);
      });
    }
    return once();
  }

  function setMode(m) {
    if (busy) return;
    busy = true;
    pendingMode = m;
    pendingAt = Date.now();
    spinState(m);                       // 立刻给出反馈，不等接口
    api('mode_set ' + m).then(function () {
      // 后端已异步重启，这里轮询到切换结束
      return pollUntilSettled(18000);
    }).then(function () {
      pendingMode = null;
      return load();
    }).catch(function (e) {
      pendingMode = null;
      load();
      alert('切换失败：' + (e && e.message ? e.message : e));
    }).then(function () { busy = false; });
  }

  // 只切换开关本身，不改模式：进阶模式下关掉某一个仍是进阶
  function setSwitch(kind, on) {
    if (busy) return;
    busy = true;
    var key = kind === 'aux' ? 'AUX_ENABLED' : 'SCENE_ENABLED';
    api('conf_set ' + key + ' ' + (on ? 1 : 0))
      .then(function () { return api('apply_async'); })
      .then(function () { return pollUntilSettled(18000); })
      .then(load)
      .catch(function (e) {
        load();
        alert('设置失败：' + (e && e.message ? e.message : e));
      })
      .then(function () { busy = false; });
  }

  // ── 运行引擎（bin=二进制 / sh=脚本）────────────────────────────────────
  // engine_get → {"engine":"bin","running":"sh","available":"bin sh","alive":1}
  // engine=配置值（下次启动用哪个）、running=当前实际在跑的、available=可切的
  var engineState = null;
  var engineBusy = false;

  function renderEngine(st) {
    engineState = st || null;
    var seg = document.getElementById('pd-eng-seg');
    var s = document.getElementById('pd-eng-s');
    if (!seg) return;
    var avail = ' ' + ((st && st.available) || 'bin') + ' ';
    var cur = (st && st.engine) || 'bin';
    var run = (st && st.running) || '';
    seg.querySelectorAll('button').forEach(function (b) {
      var e = b.getAttribute('data-e');
      var has = avail.indexOf(' ' + e + ' ') >= 0;
      var on = cur === e;
      var cls = on ? 'act' : '';
      if (!has) cls += ' na';
      b.className = cls.trim();
    });
    if (!s) return;
    if (engineBusy) {
      s.innerHTML = '<span class="pd-spin"></span>切换中…';
      return;
    }
    var name = { bin: '二进制', sh: '脚本' }[cur] || cur;
    if (!st || !st.alive) {
      s.textContent = name + ' · 未运行';
    } else if (run && run !== cur) {
      s.textContent = name + ' · 正在重启…';
    } else {
      s.textContent = name + ' · 运行中';
    }
  }

  function loadEngine() {
    if (!MOD) return;
    api('engine_get').then(function (out) {
      var st = null;
      try { st = JSON.parse(String(out).trim()); } catch (e) {}
      renderEngine(st);
      applyEngineCaps(st);
    }).catch(function () {});
  }

  // 脚本引擎不支持的能力：置灰 + 点了给提示，避免「配了没效果」
  //   - 深睡页（force-idle 由二进制引擎负责）
  //   - 调速器内核参数（GOV_TUNE_*）
  //   - SoC 基线表 profiles/*.toml
  // 两套引擎功能是一致的，差别在性能与功耗表现（C++ 更省、脚本更兼容）。
  // 这里不再置灰任何功能，只在提示语里说明「出功耗异常可试脚本引擎」。
  function applyEngineCaps(st) {
    var isSh = !!(st && st.engine === 'sh');
    var tip = '当前引擎：' + (isSh ? '脚本' : '二进制') +
      '（可在「运行引擎」切换；功能一致，差别在性能与功耗表现）';
    ['pd-ds-page', 'pd-gov-enable'].forEach(function (id) {
      var el = document.getElementById(id);
      if (el) el.title = tip;
    });
  }

  function setEngine(e) {
    if (engineBusy || !engineState) return;
    if (engineState.engine === e) return;
    var avail = ' ' + (engineState.available || 'bin') + ' ';
    if (avail.indexOf(' ' + e + ' ') < 0) { alert('该引擎文件缺失，无法切换'); return; }
    var label = { bin: '二进制', sh: '脚本' }[e] || e;
    if (!confirm('切换到「' + label + '」引擎？\n\n两套引擎功能一致，差别在性能与功耗表现：'
                 + '二进制更省、脚本更兼容（可解决部分机型功耗异常）。\n\n'
                 + '守护进程会被停止并重新启动，期间约 5~15 秒不施加限频。')) return;
    engineBusy = true;
    renderEngine({ engine: e, running: engineState.running, available: engineState.available,
                   alive: engineState.alive });
    api('engine_set ' + e).then(function () {
      return new Promise(function (r) { setTimeout(r, 2500); }).then(function () {
        return waitEngine(e, 20000);
      });
    }).then(function () {
      engineBusy = false;
      loadEngine();
      load();
    }).catch(function (err) {
      engineBusy = false;
      loadEngine();
      alert('切换失败：' + (err && err.message ? err.message : err));
    });
  }

  // 轮询到 running 变成目标引擎（或超时）
  function waitEngine(want, maxMs) {
    var started = Date.now();
    function once() {
      return api('engine_get').then(function (out) {
        var st = null;
        try { st = JSON.parse(String(out).trim()); } catch (e) {}
        if (st) {
          renderEngine(st);
          if (st.running === want && st.alive) return st;
        }
        if (Date.now() - started > maxMs) return null;
        return new Promise(function (r) { setTimeout(r, 800); }).then(once);
      });
    }
    return once();
  }

  function cards(host) { return Array.prototype.slice.call(host.querySelectorAll('.card')); }

  function findCard(host, kw) {
    var list = cards(host);
    for (var i = 0; i < list.length; i++) {
      if (list[i].id === 'pd-mode-card') continue;
      var t = list[i].textContent || '';
      if (t.indexOf(kw) >= 0) return list[i];
    }
    return null;
  }

  /* 卡片并不直接挂在 .tabpage 下，而是包在内层 wrapper 里；
     插入/移动必须以兄弟卡片的 parentElement 为基准，否则会 NotFoundError。 */
  function cardHost(host, probe) {
    if (probe && probe.parentElement) return probe.parentElement;
    var c = cards(host)[0];
    return (c && c.parentElement) || host;
  }



    // ── 内核参数总开关（只加开关，参数表单用 SPA 原生区块）──────────────
  // 原生「调速器内核参数」区块与 v1.2.5 一致，这里只在其上方插入一个总开关；
  // 关闭时把该折叠区隐藏（默认关闭）。
  function ensureGovStyle() {
    if (document.getElementById('pd-gov-style')) return;
    var st = document.createElement('style');
    st.id = 'pd-gov-style';
    st.textContent = ''
      + '.pd-gov-enable{display:flex;align-items:center;justify-content:space-between;'
      + 'gap:10px;padding:8px 0 6px}'
      + '.pd-gov-enable .t{font-size:13px}'
      + '.pd-gov-enable .d{font-size:11px;opacity:.6;margin-top:3px;line-height:1.45}'
      + '.pd-gov-enable .pd-sw{width:44px;height:26px;border-radius:13px;border:0;position:relative;'
      + 'background:rgba(128,128,128,.4);cursor:pointer;flex:0 0 auto;padding:0}'
      + '.pd-gov-enable .pd-sw.on{background:#34c759}'
      + '.pd-gov-enable .pd-sw i{position:absolute;top:3px;left:3px;width:20px;height:20px;'
      + 'border-radius:50%;background:#fff;transition:left .16s;display:block}'
      + '.pd-gov-enable .pd-sw.on i{left:21px}';
    document.head.appendChild(st);
  }

  // 只在「配置」Tab 里找调速器内核参数区块（首页永远不会有）
  function govSection() {
    var tabs = document.querySelectorAll('.tabpage');
    for (var i = 0; i < tabs.length; i++) {
      var page = tabs[i];
      if (!findCard(page, '配置备份') && !findCard(page, '辅助调速器')) continue;
      var nodes = page.querySelectorAll('div,span');
      for (var n = 0; n < nodes.length; n++) {
        var t = (nodes[n].textContent || '').trim();
        if (t.indexOf('调速器内核参数') === 0 && t.length < 24) {
          return { page: page, node: nodes[n] };
        }
      }
    }
    return null;
  }

  function applyGovVisibility(on) {
    var g = govSection();
    if (!g || !g.node) return;
    var box = g.node.closest ? g.node.closest('.gov-tun') : null;
    (box || g.node).style.display = on ? '' : 'none';
  }

  function injectGovSwitch() {
    if (!MOD) return;
    var g = govSection();
    if (!g) return;
    ensureGovStyle();
    if (!document.getElementById('pd-gov-enable')) {
      var row = document.createElement('div');
      row.id = 'pd-gov-enable';
      row.className = 'pd-gov-enable';
      row.innerHTML = '<div><div class="t">启用内核参数调整</div>'
        + '<div class="d">默认关闭；开启后按下面各项写入调速器节点，退出时自动恢复。</div></div>'
        + '<button class="pd-sw" id="pd-gov-enable-sw" type="button"><i></i></button>';
      if (!g.node.parentElement) return;
      g.node.parentElement.insertBefore(row, g.node);
      row.querySelector('#pd-gov-enable-sw').addEventListener('click', function () {
        var on = this.className.indexOf('on') < 0;
        this.className = 'pd-sw' + (on ? ' on' : '');
        applyGovVisibility(on);
        api('conf_set GOV_TUNE_ENABLED ' + (on ? 1 : 0))
          .then(function () { return api('apply_async'); })
          .catch(function (e) { alert('设置失败：' + (e && e.message ? e.message : '')); });
      });
    }
    syncGovSwitch();
    applyEngineCaps(engineState);   // 脚本引擎下把内核参数区置灰
  }

  function syncGovSwitch() {
    if (!MOD) return;
    var sw = document.getElementById('pd-gov-enable-sw');
    if (!sw) return;
    api('conf_get').then(function (out) {
      var cfg;
      try { cfg = JSON.parse(String(out).trim()); } catch (e) { return; }
      var on = cfg.GOV_TUNE_ENABLED === '1';
      sw.className = 'pd-sw' + (on ? ' on' : '');
      applyGovVisibility(on);
    }).catch(function () {});
  }

  /* 自愈：卡片一旦被挂到 #root（或 body）就会和 .container 并排显示，
     表现为「主内容被挤到左边裁切 + 卡片在右边挤成一团」。
     已经错位的用户不需要清缓存，tick 里调这个函数搬回去。 */
  function placeCard() {
    var card = document.getElementById('pd-mode-card');
    if (!card) return;
    var p = card.parentElement;
    if (!p) return;
    if (p.id !== 'root' && p !== document.body) return;   // 位置正常，不动
    var page = document.querySelector('.tabpage') || document.getElementById('root');
    if (!page) return;
    var list = page.querySelectorAll('.card');
    var any = null;
    for (var i = 0; i < list.length; i++) {
      if (list[i] !== card) { any = list[i]; break; }
    }
    if (!any || !any.parentElement) return;               // React 还没渲染完，下轮再说
    var host = any.parentElement;
    var logCard = findCard(page, '运行日志') || findCard(page, '日志');
    if (logCard && logCard.parentElement === host) host.insertBefore(card, logCard);
    else host.appendChild(card);
  }

  function build() {
    if (!MOD) return;
    if (document.getElementById('pd-mode-card')) return;
    var page = document.querySelector('.tabpage') || document.getElementById('root');
    if (!page) return;
    // 时序守卫：React 还没渲染出卡片时，page 会退化到 #root、cards() 也为空，
    // 此时挂进去会落到 #root 上。而 #root 是 display:flex 横排容器，
    // 卡片就会变成 .container 右边的第二列（主内容被挤窄、卡片内文字换行裁切）。
    // 没有真实兄弟卡片就等下一轮 tick（1.2s 后重试）。
    if (page.id === 'root' && !page.querySelector('.card')) return;

    var style = document.createElement('style');
    style.id = 'pd-mode-style';
    style.textContent = CSS;
    document.head.appendChild(style);

    var card = document.createElement('div');
    card.className = 'card';
    card.id = 'pd-mode-card';
    card.innerHTML = ''
      + '<div class="pd-h"><div class="pd-t">限频模式</div><div class="pd-s"></div></div>'
      + '<div class="pd-seg">'
      + '<button type="button" data-m="basic">基础</button>'
      + '<button type="button" data-m="advanced">进阶</button>'
      + '<button type="button" data-m="off">关闭</button>'
      + '</div>'
      + '<div class="pd-sw-row" id="pd-sw-row">'
      + chip('pd-sw-aux', '辅助调速', false)
      + chip('pd-sw-scene', '场景感知', false)
      + '</div>'
      + '<div class="pd-eng" id="pd-eng-row">'
      + '<div class="pd-eng-h"><span class="pd-eng-t">运行引擎</span>'
      + '<span class="pd-eng-s" id="pd-eng-s">—</span></div>'
      + '<div class="pd-eng-seg" id="pd-eng-seg">'
      + '<button type="button" data-e="bin">二进制</button>'
      + '<button type="button" data-e="sh">脚本</button>'
      + '</div>'
      + '</div>';

    // 插到「运行日志」卡片之前（以兄弟卡片的父容器为基准）
    var logCard = findCard(page, '运行日志') || findCard(page, '日志');
    var host = cardHost(page, logCard);
    if (logCard && logCard.parentElement === host) host.insertBefore(card, logCard);
    else host.appendChild(card);

    // 「工作原理」卡片挪到同一容器的最后
    var help = findCard(page, '工作原理');
    if (help && help.parentElement && help.parentElement !== host) {
      help.parentElement.appendChild(help);
    } else if (help) {
      host.appendChild(help);
    }

    card.querySelectorAll('.pd-seg button').forEach(function (b) {
      b.addEventListener('click', function () { setMode(b.getAttribute('data-m')); });
    });
    card.querySelector('#pd-sw-aux').addEventListener('click', function () {
      setSwitch('aux', this.className.indexOf('on') < 0);
    });
    card.querySelector('#pd-sw-scene').addEventListener('click', function () {
      setSwitch('scene', this.className.indexOf('on') < 0);
    });
    card.querySelectorAll('#pd-eng-seg button').forEach(function (b) {
      b.addEventListener('click', function () { setEngine(b.getAttribute('data-e')); });
    });

    load();
    loadEngine();
  }


  // ── 深度睡眠页（配置 Tab 的第四个分段，由 SPA 挂载 #pd-ds-page）──────────
  var DS_CSS = ''
    + '#pd-ds-page .pd-ds-card{padding:12px 14px}'
    + '#pd-ds-page .pd-row{display:flex;align-items:center;justify-content:space-between;gap:10px}'
    + '#pd-ds-page .pd-lbl{font-size:13px;font-weight:500}'
    + '#pd-ds-page .pd-desc{font-size:11px;opacity:.55;margin-top:3px;line-height:1.5}'
    + '#pd-ds-page .pd-field{margin-top:12px}'
    + '#pd-ds-page .pd-field b{display:block;font-size:12px;font-weight:500;margin-bottom:6px}'
    + '#pd-ds-page input{width:100%;box-sizing:border-box;padding:8px 10px;border-radius:10px;font-size:12px;'
    + 'border:1px solid rgba(128,128,128,.3);background:rgba(128,128,128,.08);color:inherit}'
    + '#pd-ds-page .pd-save{margin-top:14px;width:100%;padding:9px;border-radius:10px;font-size:13px;'
    + 'border:1px solid rgba(128,128,128,.32);background:rgba(128,128,128,.10);color:inherit;cursor:pointer}'
    + '#pd-ds-page .pd-save.on{background:#0a84ff;border-color:#0a84ff;color:#fff}'
    + '#pd-ds-page .pd-sw{width:44px;height:26px;border-radius:13px;border:0;position:relative;'
    + 'background:rgba(128,128,128,.4);cursor:pointer;flex:0 0 auto;padding:0}'
    + '#pd-ds-page .pd-sw.on{background:#34c759}'
    + '#pd-ds-page .pd-sw i{position:absolute;top:3px;left:3px;width:20px;height:20px;border-radius:50%;'
    + 'background:#fff;transition:left .16s;display:block}'
    + '#pd-ds-page .pd-sw.on i{left:21px}'
    + '#pd-ds-page .pd-items{display:flex;flex-direction:column;gap:6px;margin-top:6px}'
    + '#pd-ds-page .pd-item{display:flex;align-items:center;gap:8px;padding:7px 9px;border-radius:9px;'
    + 'background:rgba(128,128,128,.10)}'
    + '#pd-ds-page .pd-item .n{flex:1 1 auto;min-width:0;font-size:12.5px;overflow:hidden;'
    + 'text-overflow:ellipsis;white-space:nowrap}'
    + '#pd-ds-page .pd-item .p{font-size:10.5px;opacity:.5;max-width:46%;overflow:hidden;'
    + 'text-overflow:ellipsis;white-space:nowrap}'
    + '#pd-ds-page .pd-item button{flex:0 0 auto;width:22px;height:22px;line-height:1;border:0;'
    + 'border-radius:50%;background:rgba(255,69,58,.16);color:#ff453a;font-size:14px;cursor:pointer}'
    + '#pd-ds-page .pd-add{display:flex;gap:6px;margin-top:8px}'
    + '#pd-ds-page .pd-add button{flex:0 0 auto;padding:0 12px;border-radius:9px;font-size:13px;'
    + 'border:1px solid rgba(128,128,128,.3);background:rgba(128,128,128,.10);color:inherit;cursor:pointer}'
    + '#pd-ds-page .pd-empty{font-size:11.5px;opacity:.5;padding:4px 2px}'
    + '.pd-ds-mask{position:fixed;inset:0;background:rgba(0,0,0,.4);z-index:9999;display:flex;'
    + 'align-items:flex-end}'
    + '.pd-ds-sheet{width:100%;max-height:74vh;background:var(--bg,#1c1c1e);border-radius:16px 16px 0 0;'
    + 'padding:12px 12px calc(12px + env(safe-area-inset-bottom));display:flex;flex-direction:column;gap:8px;'
    + 'color:var(--fg,#fff)}'
    + '.pd-ds-sheet h4{margin:0;font-size:14px;font-weight:600}'
    + '.pd-ds-sheet input{padding:8px 10px;border-radius:10px;border:1px solid rgba(128,128,128,.3);'
    + 'background:rgba(128,128,128,.12);color:inherit;font-size:13px}'
    + '.pd-ds-sheet .list{overflow:auto;flex:1 1 auto;-webkit-overflow-scrolling:touch}'
    + '.pd-ds-sheet .row{display:flex;align-items:center;gap:10px;padding:9px 6px;'
    + 'border-bottom:1px solid rgba(128,128,128,.12)}'
    + '.pd-ds-sheet .row .n{flex:1 1 auto;font-size:13px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}'
    + '.pd-ds-sheet .row .p{font-size:10.5px;opacity:.5;max-width:52%;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}'
    + '.pd-ds-sheet .row.added{opacity:.45}'
    + '.pd-ds-sheet .close{position:absolute;right:14px;top:10px;border:0;background:transparent;'
    + 'font-size:16px;color:inherit;cursor:pointer}';

  function dsHost() {
    var host = document.getElementById('pd-ds-page');
    if (!host) return null;
    if (!document.getElementById('pd-ds-css')) {
      var st = document.createElement('style');
      st.id = 'pd-ds-css';
      st.textContent = DS_CSS;
      document.head.appendChild(st);
    }
    return host;
  }

  function dsItemsHtml(key, arr) {
    if (!arr || !arr.length) return '<div class="pd-empty">（空）</div>';
    var h = '';
    for (var i = 0; i < arr.length; i++) {
      var it = arr[i] || {};
      var pkg = it.pkg || '';
      var lab = it.label || pkg;
      h += '<div class="pd-item"><span class="n">' + lab + '</span>'
        + '<span class="p">' + (lab === pkg ? '' : pkg) + '</span>'
        + '<button type="button" data-k="' + key + '" data-p="' + pkg + '">×</button></div>';
    }
    return h;
  }

  function injectDsCard() {
    if (!MOD) return;
    var host = dsHost();
    if (!host) return;
    if (!host.querySelector('#pd-ds-card')) {
      host.innerHTML = ''
        + '<div class="sect-title">深度睡眠</div>'
        + '<div class="card pd-ds-card" id="pd-ds-card">'
        + '  <div class="pd-row"><div><div class="pd-lbl">熄屏进入 Doze</div>'
        + '  <div class="pd-desc" id="pd-ds-sub">熄屏且未充电满 60 秒把系统压进深度空闲，亮屏/插电立即撤销</div></div>'
        + '  <button class="pd-sw" id="pd-ds-sw" type="button"><i></i></button></div>'
        + '  <div class="pd-desc" style="margin-top:10px">不冻结任何进程，也不改 CPU 频率与调速器；只做 AOSP Doze 收口。</div>'
        + '</div>'
        + '<div class="sect-title">永久豁免 <span id="pd-ds-white-n" class="pd-desc"></span></div>'
        + '<div class="card pd-ds-card">'
        + '  <div class="pd-desc">完全不受 Doze 限制（等同系统「无限制」）。下面是装机时按 SOC 名单给本机已安装应用写入的条目，可逐条删除。</div>'
        + '  <div class="pd-items" id="pd-ds-white-list"></div>'
        + '  <div class="pd-add"><input id="pd-ds-white-add" type="text" placeholder="输入包名添加，如 com.tencent.mm">'
        + '  <button type="button" data-add="white">添加</button></div>'
        + '</div>'
        + '<div class="sect-title">推送白名单 <span id="pd-ds-push-n" class="pd-desc"></span></div>'
        + '<div class="card pd-ds-card">'
        + '  <div class="pd-desc">熄屏后仍要收消息的包，深睡期间临时加进 Doze 白名单，退出时撤销。</div>'
        + '  <div class="pd-items" id="pd-ds-push-list"></div>'
        + '  <div class="pd-add"><input id="pd-ds-push-add" type="text" placeholder="输入包名添加，如 com.tencent.mobileqq:MSF">'
        + '  <button type="button" data-add="push">添加</button></div>'
        + '</div>';
      host.querySelector('#pd-ds-sw').addEventListener('click', function () {
        var on = this.className.indexOf('on') < 0;
        var btn = this;
        api('ds_set enable ' + (on ? 1 : 0)).then(function () {
          btn.className = 'pd-sw' + (on ? ' on' : '');
          syncDsCard();
        }).catch(function (e) { alert('设置失败：' + (e && e.message ? e.message : '')); });
      });
      host.addEventListener('click', function (e) {
        var t = e.target;
        if (!t) return;
        if (t.tagName === 'BUTTON' && t.getAttribute('data-p')) {
          var k = t.getAttribute('data-k'), pkg = t.getAttribute('data-p');
          if (!k || !pkg) return;
          api('ds_del ' + k + ' ' + pkg).then(syncDsCard)
            .catch(function (err) { alert('删除失败：' + (err && err.message ? err.message : '')); });
          return;
        }
        if (t.tagName === 'BUTTON' && t.getAttribute('data-add')) {
          openAppPicker(t.getAttribute('data-add'));
        }
      });
    }
    syncDsCard();
  }

  // 从本机应用列表里挑（带中文名 + 已加状态），而不是让用户手打包名
  function openAppPicker(key) {
    if (!MOD) return;
    var mask = document.createElement('div');
    mask.className = 'pd-ds-mask';
    mask.innerHTML = '<div class="pd-ds-sheet">'
      + '<button class="close" type="button">✕</button>'
      + '<h4>' + (key === 'push' ? '添加推送白名单' : '添加永久豁免') + '</h4>'
      + '<input id="pd-ds-q" type="text" placeholder="搜索应用名或包名">'
      + '<div class="list" id="pd-ds-apps"><div class="pd-empty">读取应用列表…</div></div>'
      + '</div>';
    document.body.appendChild(mask);
    var q = mask.querySelector('#pd-ds-q');
    var list = mask.querySelector('#pd-ds-apps');
    var apps = [];
    var have = {};

    function render() {
      var kw = (q.value || '').trim().toLowerCase();
      var out = '', n = 0;
      for (var i = 0; i < apps.length; i++) {
        var a = apps[i] || {};
        var pkg = a.pkg || a[0] || '';
        var lab = a.label || a[1] || pkg;
        if (!pkg) continue;
        if (kw && lab.toLowerCase().indexOf(kw) < 0 && pkg.toLowerCase().indexOf(kw) < 0) continue;
        if (n++ > 200) break;
        var added = !!have[pkg];
        out += '<div class="row' + (added ? ' added' : '') + '" data-p="' + pkg + '">'
          + '<span class="n">' + lab + '</span><span class="p">' + (lab === pkg ? '' : pkg) + '</span>'
          + (added ? '<span class="p">已添加</span>' : '') + '</div>';
      }
      list.innerHTML = out || '<div class="pd-empty">没有匹配的应用</div>';
    }

    api('apps_all').then(function (out) {
      var lines = String(out).split('\n');
      for (var i = 0; i < lines.length; i++) {
        var m = lines[i].split('\t');
        if (!m[0]) continue;
        apps.push({ pkg: m[0], label: (m[1] || m[0]) });
      }
      apps.sort(function (x, y) { return (x.label || '').localeCompare(y.label || '', 'zh'); });
      return api('ds_get');
    }).then(function (out) {
      try {
        var d = JSON.parse(String(out).trim());
        var arr = d[key] || [];
        for (var i = 0; i < arr.length; i++) have[arr[i].pkg] = 1;
      } catch (e) {}
      render();
    }).catch(function () { list.innerHTML = '<div class="pd-empty">读取失败</div>'; });

    q.addEventListener('input', render);
    mask.querySelector('.close').addEventListener('click', function () { mask.remove(); });
    mask.addEventListener('click', function (e) {
      if (e.target === mask) { mask.remove(); return; }
      var row = e.target.closest ? e.target.closest('.row') : null;
      if (!row) return;
      var pkg = row.getAttribute('data-p');
      if (!pkg || have[pkg]) return;
      api('ds_add ' + key + ' ' + pkg).then(function () {
        have[pkg] = 1; render(); syncDsCard();
      }).catch(function (err) { alert('添加失败：' + (err && err.message ? err.message : '')); });
    });
  }

  function syncDsCard() {
    if (!MOD) return;
    var sw = document.getElementById('pd-ds-sw');
    if (!sw) return;
    api('ds_get').then(function (out) {
      var d;
      try { d = JSON.parse(String(out).trim()); } catch (e) { return; }
      var on = String(d.enable) === '1';
      sw.className = 'pd-sw' + (on ? ' on' : '');
      var sub = document.getElementById('pd-ds-sub');
      if (sub) sub.textContent = '熄屏且未充电满 60 秒把系统压进深度空闲，亮屏/插电立即撤销'
        + '（当前：' + (on ? (d.state === 'dozing' ? '深睡中' : '守候中') : '已关闭') + '）';
      var wl = document.getElementById('pd-ds-white-list');
      var pl = document.getElementById('pd-ds-push-list');
      if (wl) wl.innerHTML = dsItemsHtml('white', d.white);
      if (pl) pl.innerHTML = dsItemsHtml('push', d.push);
      var wn = document.getElementById('pd-ds-white-n');
      var pn = document.getElementById('pd-ds-push-n');
      if (wn) wn.textContent = (d.white ? d.white.length : 0) + ' 项';
      if (pn) pn.textContent = (d.push ? d.push.length : 0) + ' 项';
    }).catch(function () {});
  }

  var lastEngineTs = 0;
  function tick() {
    if (!MOD) return;
    if (!document.getElementById('pd-mode-card')) build();
    else placeCard();
    injectGovSwitch();
    injectDsCard();
    // 引擎状态可能被 APP 侧改掉，定期刷一次（读 run/status，很便宜）
    if (Date.now() - lastEngineTs > 6000) { lastEngineTs = Date.now(); loadEngine(); }
    // 页面重排后确保「工作原理」仍在最后
    var page = document.querySelector('.tabpage') || document.getElementById('root');
    if (page) {
      var help = findCard(page, '工作原理');
      if (help && help.parentElement) {
        var sibs = Array.prototype.slice.call(help.parentElement.children);
        if (sibs[sibs.length - 1] !== help) help.parentElement.appendChild(help);
      }
    }
  }

  resolveMod().then(build);
  setInterval(tick, 1200);
  setInterval(load, 8000);

  // 调试入口（与 bridge.js 的 window.__pdApi 同风格）：
  // 控制台执行 __pdEngine() 看当前引擎状态与可用项
  window.__pdEngine = function () {
    return {
      state: engineState,
      busy: engineBusy,
      reload: loadEngine,
      set: setEngine,
      render: renderEngine,
      renderMode: load,      // 触发一次限频模式渲染（回归用：确认不会清掉引擎按钮的 class）
      build: build,          // 布局回归用
      placeCard: placeCard,  // 错位自愈（布局回归用）
    };
  };
})();
