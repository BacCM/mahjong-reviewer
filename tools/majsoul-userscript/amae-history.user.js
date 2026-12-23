// ==UserScript==
// @name         Mahjong Reviewer — список игр из amae-koromo
// @namespace    https://github.com/BacCM/mahjong-reviewer
// @version      1.4.0
// @description  Собирает UUID игр со страницы игрока amae-koromo (雀魂牌谱屋), сохраняет список и передаёт токен в Mahjong Reviewer.
// @match        https://amae-koromo.sapk.ch/*
// @match        https://saki.sapk.ch/*
// @match        https://ikeda.sapk.ch/*
// @match        https://momoko.sapk.ch/*
// @run-at       document-start
// @grant        GM_xmlhttpRequest
// @grant        GM.xmlHttpRequest
// @grant        unsafeWindow
// @connect      127.0.0.1
// ==/UserScript==

(function () {
  'use strict';
  const pageWin =
    typeof unsafeWindow !== 'undefined' && unsafeWindow ? unsafeWindow : window;
  if (pageWin.__mrAmaeUserscriptInstalled) return;
  pageWin.__mrAmaeUserscriptInstalled = true;
  try {
    window.__mrAmaeUserscriptInstalled = true;
  } catch (e) {}

  const STORAGE_KEY = 'mr_amae_uuids_v1';
  const TIMES_KEY = 'mr_amae_times_v1';
  const UUID_RE = /^[0-9]{6}-[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;
  const TOKEN_URL = 'http://127.0.0.1:47653/amae-token';
  const GAMES_URL = 'http://127.0.0.1:47653/amae-games';

  let lastToken = '';
  let tokenSent = false;
  let tokenError = '';
  let lastGamesSentCount = -1;
  let lastGamesSentAt = 0;

  function normalizeBearer(value) {
    if (typeof value !== 'string') return '';
    let v = value.trim();
    if (!v) return '';
    if (/^bearer\s+/i.test(v)) v = v.replace(/^bearer\s+/i, '').trim();
    if (v.length < 16) return '';
    return v;
  }

  function sendTokenToApp(token) {
    if (!token) return;
    const expected = token;
    const onOk = (status) => {
      if (token !== expected) return;
      if (status === 200) {
        tokenSent = true;
        tokenError = '';
      } else {
        tokenSent = false;
        tokenError = 'HTTP ' + status;
      }
      updatePanel();
    };
    const onErr = () => {
      if (token !== expected) return;
      tokenSent = false;
      tokenError = 'приложение не слушает';
      updatePanel();
    };
    const payload = JSON.stringify({ token });
    const headers = { 'Content-Type': 'application/json' };
    try {
      if (typeof GM_xmlhttpRequest === 'function') {
        GM_xmlhttpRequest({
          method: 'POST',
          url: TOKEN_URL,
          headers,
          data: payload,
          onload: (r) => onOk(r && r.status),
          onerror: onErr,
        });
        return;
      }
      if (
        typeof GM !== 'undefined' &&
        GM &&
        typeof GM.xmlHttpRequest === 'function'
      ) {
        const maybe = GM.xmlHttpRequest({
          method: 'POST',
          url: TOKEN_URL,
          headers,
          data: payload,
          onload: (r) => onOk(r && r.status),
          onerror: onErr,
        });
        if (maybe && typeof maybe.then === 'function') {
          maybe
            .then((r) => onOk(r && r.status))
            .catch(() => onErr());
        }
        return;
      }
      if (typeof fetch === 'function') {
        fetch(TOKEN_URL, {
          method: 'POST',
          headers,
          body: payload,
        })
          .then((r) => onOk(r.status))
          .catch(() => onErr());
      }
    } catch (e) {
      onErr();
    }
  }

  function sendGamesToApp() {
    if (!uuids.length) return;
    const list = uuids.slice().sort((a, b) => {
      const ta = startTimes[a] || 0;
      const tb = startTimes[b] || 0;
      if (ta !== tb) return tb - ta;
      return String(b).slice(0, 6).localeCompare(String(a).slice(0, 6));
    });
    const payload = JSON.stringify({ uuids: list });
    const mark = (status) => {
      if (status === 200) {
        lastGamesSentCount = uuids.length;
        lastGamesSentAt = Date.now();
      }
    };
    const headers = { 'Content-Type': 'application/json' };
    try {
      if (typeof GM_xmlhttpRequest === 'function') {
        GM_xmlhttpRequest({
          method: 'POST',
          url: GAMES_URL,
          headers,
          data: payload,
          onload: (r) => mark(r && r.status),
          onerror: () => {},
        });
        return;
      }
      if (
        typeof GM !== 'undefined' &&
        GM &&
        typeof GM.xmlHttpRequest === 'function'
      ) {
        const maybe = GM.xmlHttpRequest({
          method: 'POST',
          url: GAMES_URL,
          headers,
          data: payload,
          onload: (r) => mark(r && r.status),
          onerror: () => {},
        });
        if (maybe && typeof maybe.then === 'function') {
          maybe
            .then((r) => mark(r && r.status))
            .catch(() => {});
        }
        return;
      }
      if (typeof fetch === 'function') {
        fetch(GAMES_URL, { method: 'POST', headers, body: payload })
          .then((r) => mark(r.status))
          .catch(() => {});
      }
    } catch (e) {}
  }

  function captureAuth(value) {
    const token = normalizeBearer(value);
    if (!token || token === lastToken) return;
    lastToken = token;
    tokenSent = false;
    tokenError = '';
    updatePanel();
    sendTokenToApp(token);
  }

  function authFromHeaders(headers) {
    if (!headers) return '';
    try {
      if (typeof headers.get === 'function') {
        return (
          headers.get('authorization') || headers.get('Authorization') || ''
        );
      }
      if (Array.isArray(headers)) {
        for (const pair of headers) {
          if (pair && String(pair[0]).toLowerCase() === 'authorization')
            return pair[1] || '';
        }
      } else if (typeof headers === 'object') {
        for (const k of Object.keys(headers)) {
          if (k.toLowerCase() === 'authorization') return headers[k] || '';
        }
      }
    } catch (e) {}
    return '';
  }

  function shouldInspectUrl(url) {
    return (
      url.indexOf('amae-koromo') !== -1 ||
      url.indexOf('player_records') !== -1 ||
      url.indexOf('games_by_id') !== -1 ||
      url.indexOf('/api/v2/') !== -1
    );
  }

  function inspectRequest(input, init) {
    try {
      const url =
        typeof input === 'string'
          ? input
          : input && input.url
          ? input.url
          : String(input || '');
      if (!shouldInspectUrl(url)) return;
      let auth = '';
      if (init && init.headers) auth = authFromHeaders(init.headers);
      if (!auth && input && input.headers)
        auth = authFromHeaders(input.headers);
      if (auth) captureAuth(auth);
    } catch (e) {}
  }

  let uuids = [];
  const startTimes = {};
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (raw) {
      const parsed = JSON.parse(raw);
      if (Array.isArray(parsed)) uuids = parsed.filter((x) => typeof x === 'string');
    }
    const rawTimes = localStorage.getItem(TIMES_KEY);
    if (rawTimes) {
      const parsed = JSON.parse(rawTimes);
      if (parsed && typeof parsed === 'object' && !Array.isArray(parsed)) {
        for (const k of Object.keys(parsed)) {
          const num = Number(parsed[k]);
          if (UUID_RE.test(k) && Number.isFinite(num) && num > 0)
            startTimes[k.toLowerCase()] = num;
        }
      }
    }
  } catch (e) {}

  function save() {
    try {
      localStorage.setItem(STORAGE_KEY, JSON.stringify(uuids));
      localStorage.setItem(TIMES_KEY, JSON.stringify(startTimes));
    } catch (e) {}
  }

  function addUuid(u, startTime) {
    if (typeof u !== 'string' || !UUID_RE.test(u)) return;
    const lower = u.toLowerCase();
    const ts = Number(startTime);
    let changed = false;
    if (!uuids.includes(lower)) {
      uuids.push(lower);
      changed = true;
    }
    if (Number.isFinite(ts) && ts > 0 && startTimes[lower] !== ts) {
      startTimes[lower] = ts;
      changed = true;
    }
    if (changed) {
      save();
      updatePanel();
    }
  }

  function collectFromJson(data) {
    const arr = Array.isArray(data)
      ? data
      : data && Array.isArray(data.result)
      ? data.result
      : data && Array.isArray(data.games)
      ? data.games
      : null;
    if (!arr) return;
    for (const item of arr) {
      if (item && typeof item === 'object') {
        addUuid(
          item.uuid || item.game_uuid || '',
          item.startTime || item.start_time || item.start_time_ms || 0
        );
      }
    }
  }

  const originalFetch = pageWin.fetch;
  if (typeof originalFetch === 'function') {
    pageWin.fetch = function (input, init) {
      inspectRequest(input, init);
      const url =
        typeof input === 'string'
          ? input
          : input && input.url
          ? input.url
          : String(input || '');
      const promise = originalFetch.apply(pageWin, arguments);
      if (url.indexOf('player_records') !== -1 || url.indexOf('games_by_id') !== -1) {
        try {
          promise
            .then((resp) => {
              try {
                resp
                  .clone()
                  .json()
                  .then((data) => {
                    collectFromJson(data);
                  })
                  .catch(() => {});
              } catch (e) {}
            })
            .catch(() => {});
        } catch (e) {}
      }
      return promise;
    };
  }

  // Capture Authorization and list responses from XHR as a fallback.
  const PageXHR = pageWin.XMLHttpRequest;
  if (typeof PageXHR === 'function' && PageXHR.prototype) {
    const originalSetHeader = PageXHR.prototype.setRequestHeader;
    if (typeof originalSetHeader === 'function') {
      PageXHR.prototype.setRequestHeader = function (name, value) {
        try {
          if (String(name).toLowerCase() === 'authorization') captureAuth(value);
        } catch (e) {}
        return originalSetHeader.apply(this, arguments);
      };
    }
    const originalOpen = PageXHR.prototype.open;
    if (typeof originalOpen === 'function') {
      PageXHR.prototype.open = function (method, url) {
        try {
          this.__mrUrl = String(url || '');
        } catch (e) {}
        return originalOpen.apply(this, arguments);
      };
    }
    const originalSend = PageXHR.prototype.send;
    if (typeof originalSend === 'function') {
      PageXHR.prototype.send = function () {
        try {
          const url = this.__mrUrl || '';
          if (url.indexOf('player_records') !== -1 || url.indexOf('games_by_id') !== -1) {
            this.addEventListener('load', () => {
              try {
                if (this.responseType === 'json') collectFromJson(this.response);
                else if (!this.responseType || this.responseType === 'text')
                  collectFromJson(JSON.parse(this.responseText));
              } catch (e) {}
            });
          }
        } catch (e) {}
        return originalSend.apply(this, arguments);
      };
    }
  }

  // Keep sending the token and the collected UUID list while this page is
  // open: the app listens in the background and may be opened later.
  setInterval(() => {
    if (lastToken) sendTokenToApp(lastToken);
    if (
      uuids.length &&
      (uuids.length !== lastGamesSentCount ||
        Date.now() - lastGamesSentAt > 10000)
    ) {
      sendGamesToApp();
    }
  }, 2500);

  // Also pull UUIDs from fetched links/JSON in DOM occasionally (in case API
  // responses were cached before the script attached).
  const linkRe = /paipu=([0-9]{6}-[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})/gi;
  function scanDom() {
    try {
      if (!document.body) return;
      const html = document.body.innerHTML || '';
      let m;
      while ((m = linkRe.exec(html)) !== null) addUuid(m[1]);
    } catch (e) {}
  }

  let panel = null;
  let countEl = null;
  let copyTokenBtn = null;
  let saveTokenBtn = null;

  function downloadTextFile(name, text) {
    const blob = new Blob([text], { type: 'text/plain;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = name;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  }

  function fallbackCopy(text) {
    try {
      const ta = document.createElement('textarea');
      ta.value = text;
      ta.style.cssText = 'position:fixed;left:-9999px;top:-9999px;';
      document.body.appendChild(ta);
      ta.select();
      document.execCommand('copy');
      ta.remove();
    } catch (e) {}
  }

  function copyTokenToClipboard() {
    if (!lastToken) return;
    try {
      if (navigator.clipboard && navigator.clipboard.writeText) {
        navigator.clipboard
          .writeText(lastToken)
          .then(() => {
            if (copyTokenBtn) {
              copyTokenBtn.textContent = 'Скопирован';
              setTimeout(() => {
                if (copyTokenBtn) copyTokenBtn.textContent = 'Копировать токен';
              }, 1500);
            }
          })
          .catch(() => fallbackCopy(lastToken));
      } else {
        fallbackCopy(lastToken);
      }
    } catch (e) {
      fallbackCopy(lastToken);
    }
  }

  function ensurePanel() {
    if (panel) return;
    if (!document.body) return;
    panel = document.createElement('div');
    panel.id = 'mr-amae-panel';
    panel.style.cssText =
      'position:fixed;right:12px;bottom:12px;z-index:2147483647;' +
      'background:rgba(20,24,34,.92);color:#e8edf7;border:1px solid #4a5875;' +
      'border-radius:8px;padding:8px 10px;font:12px/1.4 sans-serif;' +
      'box-shadow:0 2px 10px rgba(0,0,0,.4);display:flex;gap:8px;align-items:center;flex-wrap:wrap;max-width:calc(100vw - 48px);';
    countEl = document.createElement('span');
    countEl.title =
      'Токен отправляется в приложение, когда открыт диалог «Mahjong Soul…» → «Получить токен…». Если не отправляется — сохраните файл и выберите его в диалоге.';
    panel.appendChild(countEl);

    copyTokenBtn = document.createElement('button');
    copyTokenBtn.textContent = 'Копировать токен';
    copyTokenBtn.style.cssText =
      'background:#3a4357;color:#dbe4f5;border:0;border-radius:5px;padding:4px 8px;cursor:pointer;';
    copyTokenBtn.onclick = copyTokenToClipboard;
    copyTokenBtn.style.display = 'none';
    panel.appendChild(copyTokenBtn);

    saveTokenBtn = document.createElement('button');
    saveTokenBtn.textContent = 'Скачать токен';
    saveTokenBtn.style.cssText =
      'background:#3a4357;color:#dbe4f5;border:0;border-radius:5px;padding:4px 8px;cursor:pointer;';
    saveTokenBtn.onclick = () => {
      if (lastToken) downloadTextFile('amae-token.txt', lastToken + '\n');
    };
    saveTokenBtn.style.display = 'none';
    panel.appendChild(saveTokenBtn);

    const btn = document.createElement('button');
    btn.textContent = 'Скачать список';
    btn.style.cssText =
      'background:#2b6cb0;color:#fff;border:0;border-radius:5px;padding:4px 8px;cursor:pointer;';
    btn.onclick = () => {
      scanDom();
      const text = uuids.join('\n') + (uuids.length ? '\n' : '');
      const blob = new Blob([text], { type: 'text/plain;charset=utf-8' });
      const url = URL.createObjectURL(blob);
      const a = document.createElement('a');
      a.href = url;
      a.download = 'majsoul-games.txt';
      document.body.appendChild(a);
      a.click();
      a.remove();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    };
    panel.appendChild(btn);

    const clear = document.createElement('button');
    clear.textContent = 'Очистить';
    clear.style.cssText =
      'background:#3a4357;color:#dbe4f5;border:0;border-radius:5px;padding:4px 8px;cursor:pointer;';
    clear.onclick = () => {
      uuids = [];
      for (const k of Object.keys(startTimes)) delete startTimes[k];
      save();
      updatePanel();
    };
    panel.appendChild(clear);
    document.body.appendChild(panel);
    updatePanel();
  }

  function updatePanel() {
    if (countEl) {
      let text = 'amae-koromo: игр ' + uuids.length;
      if (lastToken) {
        if (tokenSent) text += ' · токен отправлен';
        else if (tokenError) text += ' · токен найден (' + tokenError + ')';
        else text += ' · токен найден';
      }
      countEl.textContent = text;
    }
    if (copyTokenBtn)
      copyTokenBtn.style.display = lastToken ? '' : 'none';
    if (saveTokenBtn)
      saveTokenBtn.style.display = lastToken ? '' : 'none';
  }

  if (document.readyState === 'loading') {
    document.addEventListener(
      'DOMContentLoaded',
      () => {
        ensurePanel();
        scanDom();
      },
      { once: true }
    );
  } else {
    ensurePanel();
    scanDom();
  }
  setInterval(() => {
    if (!panel) ensurePanel();
    else if (document.body && !document.body.contains(panel)) document.body.appendChild(panel);
  }, 2500);
})();
