// ==UserScript==
// @name         Mahjong Reviewer — список игр из amae-koromo
// @namespace    https://github.com/BacCM/mahjong-reviewer
// @version      1.0.0
// @description  Собирает UUID игр со страницы игрока amae-koromo (雀魂牌谱屋) и сохраняет список для mr-fetch.
// @match        https://amae-koromo.sapk.ch/*
// @match        https://saki.sapk.ch/*
// @match        https://ikeda.sapk.ch/*
// @match        https://momoko.sapk.ch/*
// @run-at       document-start
// @grant        none
// ==/UserScript==

(function () {
  'use strict';
  if (window.__mrAmaeUserscriptInstalled) return;
  window.__mrAmaeUserscriptInstalled = true;

  const STORAGE_KEY = 'mr_amae_uuids_v1';
  const UUID_RE = /^[0-9]{6}-[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;

  let uuids = [];
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (raw) {
      const parsed = JSON.parse(raw);
      if (Array.isArray(parsed)) uuids = parsed.filter((x) => typeof x === 'string');
    }
  } catch (e) {}

  function save() {
    try {
      localStorage.setItem(STORAGE_KEY, JSON.stringify(uuids));
    } catch (e) {}
  }

  function addUuid(u) {
    if (typeof u !== 'string' || !UUID_RE.test(u)) return;
    const lower = u.toLowerCase();
    if (!uuids.includes(lower)) {
      uuids.push(lower);
      save();
      updatePanel();
    }
  }

  const originalFetch = window.fetch;
  if (typeof originalFetch === 'function') {
    window.fetch = function (input, init) {
      const url =
        typeof input === 'string'
          ? input
          : input && input.url
          ? input.url
          : String(input || '');
      const promise = originalFetch.apply(this, arguments);
      if (url.indexOf('player_records') !== -1 || url.indexOf('games_by_id') !== -1) {
        try {
          promise
            .then((resp) => {
              try {
                resp
                  .clone()
                  .json()
                  .then((data) => {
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
                        addUuid(item.uuid || item.game_uuid || '');
                      }
                    }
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

  function ensurePanel() {
    if (panel) return;
    if (!document.body) return;
    panel = document.createElement('div');
    panel.id = 'mr-amae-panel';
    panel.style.cssText =
      'position:fixed;right:12px;bottom:12px;z-index:2147483647;' +
      'background:rgba(20,24,34,.92);color:#e8edf7;border:1px solid #4a5875;' +
      'border-radius:8px;padding:8px 10px;font:12px/1.4 sans-serif;' +
      'box-shadow:0 2px 10px rgba(0,0,0,.4);display:flex;gap:8px;align-items:center;';
    countEl = document.createElement('span');
    panel.appendChild(countEl);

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
      save();
      updatePanel();
    };
    panel.appendChild(clear);
    document.body.appendChild(panel);
    updatePanel();
  }

  function updatePanel() {
    if (countEl) countEl.textContent = 'amae-koromo: игр ' + uuids.length;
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
