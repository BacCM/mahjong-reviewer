// ==UserScript==
// @name         Mahjong Reviewer — список игр Mahjong Soul
// @namespace    https://github.com/BacCM/mahjong-reviewer
// @version      1.0.0
// @description  Собирает UUID игр из истории Mahjong Soul и сохраняет их списком для mr-fetch.
// @match        https://mahjongsoul.game.yo-star.com/*
// @match        https://game.majsoul.com/*
// @match        https://game.maj-soul.com/*
// @match        https://game.maj-soul.net/*
// @match        https://mahjongsoul.com/*
// @match        https://game.mahjongsoul.com/*
// @match        https://majsoul.union-game.com/*
// @run-at       document-start
// @grant        none
// ==/UserScript==

(function () {
  'use strict';
  if (window.__mrHistoryUserscriptInstalled) return;
  window.__mrHistoryUserscriptInstalled = true;

  const STORAGE_KEY = 'mr_majsoul_uuids_v1';
  const UUID_RE = /[0-9]{6}-[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}/gi;
  const INTERESTING = [
    'fetchGameRecordList',
    'fetchGameRecordListV2',
    'fetchNextGameRecordList',
    'fetchGameRecordsDetail',
    'fetchGameRecordsDetailV2',
    'fetchCollectedGameRecordList',
  ];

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
    const lower = String(u).toLowerCase();
    if (!uuids.includes(lower)) {
      uuids.push(lower);
      save();
      updatePanel();
    }
  }

  function addFromBytes(bytes) {
    let text = '';
    // UUID is ASCII; decode in chunks to avoid call-stack issues.
    const CHUNK = 0x8000;
    for (let i = 0; i < bytes.length; i += CHUNK) {
      text += String.fromCharCode.apply(null, bytes.subarray(i, i + CHUNK));
    }
    UUID_RE.lastIndex = 0;
    let m;
    while ((m = UUID_RE.exec(text)) !== null) {
      addUuid(m[0]);
    }
  }

  // Minimal protobuf reader for the outer Wrapper:
  //   field 1: string name, field 2: bytes data.
  function readWrapperFields(bytes) {
    let pos = 0;
    const out = {};
    function varint() {
      let v = 0;
      let shift = 0;
      while (pos < bytes.length) {
        const b = bytes[pos++];
        v |= (b & 0x7f) << shift;
        if ((b & 0x80) === 0) return v;
        shift += 7;
        if (shift > 56) throw new Error('varint');
      }
      throw new Error('eof');
    }
    function skip(wire) {
      if (wire === 0) {
        varint();
      } else if (wire === 1) {
        pos += 8;
      } else if (wire === 2) {
        const len = varint();
        pos += len;
      } else if (wire === 5) {
        pos += 4;
      } else {
        throw new Error('wire ' + wire);
      }
    }
    while (pos < bytes.length) {
      const key = varint();
      const id = key >>> 3;
      const wire = key & 7;
      if (wire === 2) {
        const len = varint();
        if (pos + len > bytes.length) break;
        const slice = bytes.subarray(pos, pos + len);
        pos += len;
        if (id === 1 && out.name === undefined) {
          let s = '';
          for (let i = 0; i < slice.length; i++) s += String.fromCharCode(slice[i]);
          out.name = s;
        } else if (id === 2) {
          out.data = slice;
        }
      } else {
        skip(wire);
      }
    }
    if (out.name !== undefined) {
      try {
        out.name = decodeURIComponent(escape(out.name));
      } catch (e) {}
    }
    return out;
  }

  function isInteresting(name) {
    if (!name) return false;
    return INTERESTING.some((m) => name.indexOf(m) !== -1);
  }

  function toBytes(data) {
    if (data instanceof ArrayBuffer) return new Uint8Array(data);
    if (ArrayBuffer.isView(data)) {
      return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
    }
    return null;
  }

  function handleSend(ws, data) {
    let bytes = toBytes(data);
    if (!bytes || bytes.length < 4 || bytes[0] !== 2) return;
    try {
      const id = bytes[1] | (bytes[2] << 8);
      const wrapper = readWrapperFields(bytes.subarray(3));
      if (!ws.__mrPending) ws.__mrPending = new Map();
      if (isInteresting(wrapper.name)) {
        ws.__mrPending.set(id, wrapper.name);
      } else {
        ws.__mrPending.delete(id);
      }
    } catch (e) {}
  }

  function handleReceive(ws, data) {
    const bytes = toBytes(data);
    if (!bytes || bytes.length < 4 || bytes[0] !== 3) return;
    try {
      const id = bytes[1] | (bytes[2] << 8);
      const pending = ws.__mrPending;
      if (!pending || !pending.has(id)) return;
      const method = pending.get(id);
      pending.delete(id);
      if (!isInteresting(method)) return;
      const wrapper = readWrapperFields(bytes.subarray(3));
      if (wrapper.data) addFromBytes(wrapper.data);
    } catch (e) {}
  }

  function handleBlob(ws, blob, kind, data) {
    try {
      const reader = new FileReader();
      reader.onload = () => {
        try {
          if (kind === 'send') handleSend(ws, reader.result);
          else handleReceive(ws, reader.result);
        } catch (e) {}
      };
      reader.readAsArrayBuffer(blob);
    } catch (e) {}
    void data;
  }

  // ---- WebSocket hook -------------------------------------------------------
  let OriginalWebSocket = null;
  try {
    OriginalWebSocket = window.WebSocket;
  } catch (e) {}

  if (OriginalWebSocket) {
    const proto = OriginalWebSocket.prototype;
    const origSend = proto.send;
    proto.send = function (data) {
      try {
        if (this && this.__mrHooked) {
          if (typeof Blob !== 'undefined' && data instanceof Blob) {
            handleBlob(this, data, 'send', data);
          } else {
            handleSend(this, data);
          }
        }
      } catch (e) {}
      return origSend.apply(this, arguments);
    };

    function WrappedWebSocket(url, protocols) {
      const ws =
        protocols === undefined
          ? new OriginalWebSocket(url)
          : new OriginalWebSocket(url, protocols);
      try {
        if (String(url).indexOf('/gateway') !== -1) {
          ws.__mrHooked = true;
          ws.__mrPending = new Map();
          ws.addEventListener('message', (ev) => {
            try {
              if (typeof Blob !== 'undefined' && ev.data instanceof Blob) {
                handleBlob(ws, ev.data, 'recv', ev.data);
              } else {
                handleReceive(ws, ev.data);
              }
            } catch (e) {}
          });
        }
      } catch (e) {}
      return ws;
    }
    WrappedWebSocket.prototype = proto;
    ['CONNECTING', 'OPEN', 'CLOSING', 'CLOSED'].forEach((k) => {
      WrappedWebSocket[k] = OriginalWebSocket[k];
    });
    try {
      window.WebSocket = WrappedWebSocket;
    } catch (e) {}
  }

  // ---- Floating panel -------------------------------------------------------
  let panel = null;
  let countEl = null;

  function ensurePanel() {
    if (panel) return;
    if (!document.body) return;
    panel = document.createElement('div');
    panel.id = 'mr-majsoul-panel';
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
    if (countEl) countEl.textContent = 'Mahjong Soul: игр ' + uuids.length;
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', ensurePanel, { once: true });
  } else {
    ensurePanel();
  }
  const panelTimer = setInterval(() => {
    if (!panel) ensurePanel();
    else if (!document.body.contains(panel)) document.body.appendChild(panel);
  }, 2000);
  setTimeout(() => clearInterval(panelTimer), 120000);
})();
