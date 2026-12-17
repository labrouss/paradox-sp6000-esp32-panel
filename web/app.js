'use strict';
// Paradox ESP32 operator panel - single page app (no build step, no external requests).

// Older mobile browsers (iOS < 14, old Android WebView) lack replaceChildren
if (!Element.prototype.replaceChildren) {
  Element.prototype.replaceChildren = function (...nodes) { while (this.firstChild) this.removeChild(this.firstChild); this.append(...nodes); };
}

// Show script errors on the page: phones have no developer console
function showFatal(msg) {
  let b = document.getElementById('fatal');
  if (!b) {
    b = document.createElement('div');
    b.id = 'fatal';
    b.className = 'banner red';
    b.style.margin = '12px';
    document.body.prepend(b);
  }
  b.textContent = 'App error: ' + msg + ' (' + navigator.userAgent + ')';
}
window.addEventListener('error', (e) => showFatal((e.message || 'error') + (e.filename ? ' @ ' + e.filename.split('/').pop() + ':' + e.lineno : '')));
window.addEventListener('unhandledrejection', (e) => showFatal(String((e.reason && e.reason.message) || e.reason)));

// ---------------------------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------------------------
const $ = (s) => document.querySelector(s);
function h(tag, props, ...kids) {
  const el = document.createElement(tag);
  for (const [k, v] of Object.entries(props || {})) {
    if (v == null || v === false) continue;
    if (k === 'class') el.className = v;
    else if (k === 'style') Object.assign(el.style, v);
    else if (k.startsWith('on')) el.addEventListener(k.slice(2), v);
    else if (k === 'value') el.value = v;
    else if (k === 'checked') el.checked = !!v;
    else el.setAttribute(k, v === true ? '' : v);
  }
  for (const c of kids.flat(Infinity)) {
    if (c == null || c === false) continue;
    el.append(c instanceof Node ? c : document.createTextNode(String(c)));
  }
  return el;
}
const mount = (el, ...kids) => el.replaceChildren(...kids.flat(Infinity).filter((k) => k != null && k !== false));
// Inputs whose value must be sent exactly as typed (no auto-capitalise/correct, e.g. Wi-Fi passwords with spaces)
const LITERAL = { autocapitalize: 'none', autocorrect: 'off', spellcheck: 'false', autocomplete: 'off' };
// Pasted text can carry non-breaking or zero-width spaces that look like normal ones
const cleanSecret = (v) => v.replace(/[\u00a0\u2007\u202f]/g, ' ').replace(/[\u200b-\u200d\ufeff]/g, '');
const C = { green: '#3DD68C', blue: '#4C8DFF', amber: '#F0A23B', red: '#E5484D', violet: '#B48CFF', muted: '#9AA3AF' };
const pad2 = (n) => String(n).padStart(2, '0');
const fmtTime = (ts) => { const d = new Date(ts * 1000); return pad2(d.getHours()) + ':' + pad2(d.getMinutes()); };
const fmtDay = (ts) => {
  const d = new Date(ts * 1000), t = new Date(), y = new Date(Date.now() - 86400000);
  if (d.toDateString() === t.toDateString()) return 'Today';
  if (d.toDateString() === y.toDateString()) return 'Yesterday';
  return d.toLocaleDateString(undefined, { weekday: 'short', day: 'numeric', month: 'short' });
};
const ago = (sec) => sec < 60 ? sec + ' s ago' : sec < 3600 ? Math.round(sec / 60) + ' min ago' : Math.round(sec / 3600) + ' h ago';
const dur = (sec) => sec >= 86400 ? Math.floor(sec / 86400) + ' d ' + Math.floor(sec % 86400 / 3600) + ' h' : Math.floor(sec / 3600) + ' h ' + Math.floor(sec % 3600 / 60) + ' m';

const S = { state: null, setup: null, events: [], eventsCat: 'all', eventsDone: false, ws: null, wsOk: false, poll: null,
  part: 1, stats: { period: 'month', zone: 0, pick: null }, diagPaused: false, diagTimer: null };

// ---------------------------------------------------------------------------------------------
// API
// ---------------------------------------------------------------------------------------------
class ApiError extends Error { constructor(status, msg) { super(msg); this.status = status; } }
async function api(path, body, extraHeaders) {
  const opt = { credentials: 'same-origin', headers: {} };
  if (body !== undefined) {
    opt.method = 'POST';
    opt.headers['Content-Type'] = 'application/json';
    opt.headers['X-PF'] = '1';
    opt.body = JSON.stringify(body);
  }
  Object.assign(opt.headers, extraHeaders || {});
  const r = await fetch(path, opt);
  let j = {};
  try { j = await r.json(); } catch (e) { /* empty */ }
  if (r.status === 401 && !path.startsWith('/api/login') && !path.startsWith('/api/setup')) { goLogin(); throw new ApiError(401, 'Not signed in'); }
  if (!r.ok) throw new ApiError(r.status, j.error || ('HTTP ' + r.status));
  return j;
}

function toast(text, kind) {
  const t = h('div', { class: kind || '' }, text);
  $('#toasts').append(t);
  setTimeout(() => t.remove(), 4000);
}

function openSheet(...content) {
  const s = $('#sheet');
  s.replaceChildren(h('div', { role: 'dialog', 'aria-modal': 'true' }, content));
  s.hidden = false;
  s.onclick = (e) => { if (e.target === s) closeSheet(); };
  const f = s.querySelector('input,button');
  if (f) f.focus();
}
function closeSheet() { const s = $('#sheet'); s.hidden = true; s.replaceChildren(); }
const sheetOpen = () => !$('#sheet').hidden;

// PIN keypad sheet -> Promise<string|null>
function askPin(title) {
  return new Promise((resolve) => {
    let pin = '';
    const dots = h('div', { class: 'dots', 'aria-label': 'PIN digits entered' });
    const draw = () => dots.replaceChildren(...[0, 1, 2, 3, 4, 5].slice(0, Math.max(4, pin.length)).map((i) => h('span', { class: i < pin.length ? 'f' : '' })));
    draw();
    const done = (v) => { closeSheet(); resolve(v); };
    const keys = ['1', '2', '3', '4', '5', '6', '7', '8', '9', 'Cancel', '0', 'OK'].map((k) => h('button', {
      'aria-label': k === 'OK' ? 'Confirm PIN' : k === 'Cancel' ? 'Cancel' : 'Digit ' + k,
      style: k.length > 1 ? { fontSize: '15px' } : null,
      onclick: () => {
        if (k === 'Cancel') return done(null);
        if (k === 'OK') return pin.length >= 4 && done(pin);
        if (pin.length < 8) { pin += k; draw(); }
      } }, k));
    openSheet(h('h2', { style: { textAlign: 'center', fontSize: '17px' } }, title), dots,
      h('div', { class: 'keypad' }, keys),
      h('button', { class: 'btn', onclick: () => { pin = pin.slice(0, -1); draw(); } }, 'Delete digit'),
      h('p', { class: 'small muted', style: { margin: 0, textAlign: 'center' } }, 'Your operator PIN. 3 wrong tries lock it for 60 s.'));
  });
}

async function withPin(title, fn) {
  const pin = await askPin(title);
  if (!pin) return false;
  try { await fn(pin); return true; } catch (e) { toast(e.message, 'error'); return false; }
}

// ---------------------------------------------------------------------------------------------
// Live updates
// ---------------------------------------------------------------------------------------------
function connectLive() {
  if (S.ws) return;
  try {
    const ws = new WebSocket((location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + '/ws');
    S.ws = ws;
    ws.onopen = () => { S.wsOk = true; stopPoll(); };
    ws.onmessage = (m) => {
      let d; try { d = JSON.parse(m.data); } catch (e) { return; }
      if (d.type === 'state') { const me = S.state && S.state.me; S.state = d; if (me) S.state.me = me; refresh(); }
      else if (d.type === 'event') onLiveEvent(d.e);
      else if (d.type === 'toast') toast(d.text, d.kind);
    };
    ws.onclose = () => { S.ws = null; S.wsOk = false; startPoll(); setTimeout(() => { if (S.state) connectLive(); }, 5000); };
    setInterval(() => { if (ws.readyState === 1) ws.send('ping'); }, 25000);
  } catch (e) { startPoll(); }
  setTimeout(() => { if (!S.wsOk) startPoll(); }, 3000);
}
function startPoll() {
  if (S.poll) return;
  S.poll = setInterval(async () => {
    try { S.state = await api('/api/state'); refresh(); } catch (e) { /* ignore */ }
  }, 3000);
}
function stopPoll() { clearInterval(S.poll); S.poll = null; }

function onLiveEvent(e) {
  if (e.stored) {
    S.events.unshift(e);
    if (S.events.length > 300) S.events.length = 300;
  }
  if (e.level >= 50) toast(e.text, 'error');
  if (route() === 'events' && !sheetOpen()) render();
}

function refresh() {
  const r = route();
  if (sheetOpen() || (document.activeElement && document.activeElement.tagName === 'INPUT')) return;
  if (r === 'home' || r === 'settings') render();
}

// ---------------------------------------------------------------------------------------------
// Router
// ---------------------------------------------------------------------------------------------
const route = () => (location.hash.replace(/^#\//, '') || 'home').split('/')[0];
function setNav(show) {
  const nav = $('#nav');
  nav.hidden = !show;
  const r = route();
  const tab = ['zones', 'security', 'system', 'diagnostics', 'log'].includes(r) ? 'settings' : r;
  nav.querySelectorAll('a').forEach((a) => a.classList.toggle('on', a.dataset.tab === tab));
}
function goLogin() {
  S.state = null;
  if (S.ws) S.ws.close();
  // Setting the same hash fires no hashchange (e.g. page opened on #/login), so render explicitly
  if (location.hash === '#/login') render(); else location.hash = '#/login';
}
window.addEventListener('hashchange', render);

async function boot() {
  try { S.setup = await api('/api/setup'); } catch (e) { S.setup = { needed: false }; }
  if (S.setup.needed) { if (location.hash !== '#/setup') history.replaceState(null, '', '#/setup'); return render(); }
  try { S.state = await api('/api/state'); } catch (e) { return render(); }
  if (route() === 'login' || route() === 'setup') history.replaceState(null, '', '#/home');
  connectLive();
  render();
}

function render() {
  clearInterval(S.diagTimer);
  clearTimeout(S.logTimer);
  const r = route();
  const v = $('#view');
  if (r === 'setup') { setNav(false); return viewSetup(v); }
  if (r === 'login' || !S.state) { setNav(false); return viewLogin(v); }
  setNav(true);
  const views = { home: viewHome, events: viewEvents, stats: viewStats, settings: viewSettings, zones: viewZones,
    security: viewSecurity, system: viewSystem, diagnostics: viewDiag, log: viewLog };
  try {
    const res = (views[r] || viewHome)(v);
    if (res && res.catch) res.catch((e) => showFatal(e.message));
  } catch (e) { showFatal(e.message + (e.stack ? ' | ' + e.stack.split('\n')[1] : '')); }
}

// ---------------------------------------------------------------------------------------------
// Sign-in, two-factor, first-run setup
// ---------------------------------------------------------------------------------------------
const shield = () => {
  const s = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
  s.setAttribute('width', '24'); s.setAttribute('height', '24'); s.setAttribute('viewBox', '0 0 24 24'); s.setAttribute('aria-hidden', 'true');
  s.innerHTML = '<path d="M12 3l8 3v6c0 4.5-3.4 8-8 9-4.6-1-8-4.5-8-9V6l8-3z" fill="none" stroke="#E8EBF0" stroke-width="1.8" stroke-linejoin="round"/><path d="M9 12l2 2 4-4" fill="none" stroke="#E8EBF0" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"/>';
  return h('div', { class: 'logo' }, s);
};

function codeEntry(onDone) {
  let code = '';
  const boxes = h('div', { class: 'boxes', 'aria-label': 'Authenticator code' });
  const draw = () => boxes.replaceChildren(...[0, 1, 2, 3, 4, 5].map((i) => h('span', { class: i === code.length ? 'cur' : '' }, code[i] || '')));
  draw();
  const press = (k) => {
    if (k === 'Clear') code = ''; else if (k === '⌫') code = code.slice(0, -1); else if (code.length < 6) code += k;
    draw();
    if (code.length === 6) { const c = code; code = ''; setTimeout(draw, 300); onDone(c); }
  };
  const pad = h('div', { class: 'keypad' }, ['1', '2', '3', '4', '5', '6', '7', '8', '9', 'Clear', '0', '⌫'].map((k) =>
    h('button', { 'aria-label': k === '⌫' ? 'Delete digit' : k === 'Clear' ? 'Clear code' : 'Digit ' + k, style: k === 'Clear' ? { fontSize: '14px' } : null, onclick: () => press(k) }, k)));
  const onKey = (e) => { if (/^[0-9]$/.test(e.key)) press(e.key); else if (e.key === 'Backspace') press('⌫'); };
  return { boxes, pad, onKey };
}

function viewLogin(v) {
  let ticket = null, recovery = false;
  const err = h('div', { class: 'err', role: 'alert' });
  const user = h('input', { type: 'text', autocomplete: 'username', autocapitalize: 'none', required: true });
  const pass = h('input', { type: 'password', autocomplete: 'current-password', required: true });
  const trust = h('input', { type: 'checkbox' });
  const title = h('h1', {}, 'Sign in');
  const sub = h('p', { class: 'muted', style: { margin: 0 } }, 'Your account, then a code from your authenticator app.');
  const body = h('div', { class: 'col', style: { gap: '16px' } });

  const showPassword = () => {
    title.textContent = 'Sign in';
    sub.textContent = 'Your account, then a code from your authenticator app.';
    body.replaceChildren(h('form', { class: 'col', style: { gap: '16px' }, onsubmit: async (e) => {
      e.preventDefault();
      err.textContent = '';
      try {
        const r = await api('/api/login', { user: user.value.trim(), pass: pass.value });
        if (r.next === 'totp') { ticket = r.ticket; showCode(); } else boot();
      } catch (x) { err.textContent = x.message; }
    } }, h('label', { class: 'field' }, 'Username', user), h('label', { class: 'field' }, 'Password', pass),
    h('button', { class: 'btn primary', type: 'submit' }, 'Sign in'), err),
    h('div', { class: 'card pad small muted col', style: { gap: '4px' } }, h('span', {}, location.protocol === 'https:' ? 'HTTPS · local network or VPN only' : 'Not encrypted - use HTTPS or a VPN'), h('span', {}, '5 failed attempts lock sign-in for 15 minutes')));
  };

  const verify = async (code) => {
    err.textContent = '';
    try { await api('/api/login/2fa', { ticket, code, recovery, trust: trust.checked }); document.removeEventListener('keydown', ce.onKey); boot(); }
    catch (x) { err.textContent = x.message; if (x.status === 401 && /expired/i.test(x.message)) showPassword(); }
  };
  const ce = codeEntry(verify);
  const showCode = () => {
    title.textContent = 'Two-factor code';
    sub.textContent = 'Enter the 6-digit code from your authenticator app.';
    document.addEventListener('keydown', ce.onKey);
    body.replaceChildren(ce.boxes, ce.pad, h('label', { class: 'check' }, trust, 'Trust this device for 30 days'), err,
      h('button', { class: 'btn', style: { border: 0, background: 'none', color: '#8DB6FF' }, onclick: showRecovery }, 'Use a recovery code instead'));
  };
  const showRecovery = () => {
    recovery = true;
    document.removeEventListener('keydown', ce.onKey);
    title.textContent = 'Recovery code';
    sub.textContent = 'Each recovery code works once.';
    const inp = h('input', { type: 'text', autocomplete: 'one-time-code', placeholder: 'XXXXX-XXXXX', autocapitalize: 'characters' });
    body.replaceChildren(h('form', { class: 'col', style: { gap: '16px' }, onsubmit: (e) => { e.preventDefault(); verify(inp.value); } },
      h('label', { class: 'field' }, 'Recovery code', inp), h('label', { class: 'check' }, trust, 'Trust this device for 30 days'),
      h('button', { class: 'btn primary', type: 'submit' }, 'Verify'), err));
  };
  showPassword();
  mount(v, h('div', { class: 'center' }, h('div', { class: 'col', style: { gap: '10px' } }, shield(), h('span', { class: 'eyebrow' }, 'Paradox · ESP32'), title, sub), body));
}

function qrSvg(text) {
  const box = h('div', { class: 'qr', role: 'img', 'aria-label': 'QR code for your authenticator app' });
  if (window.qrcode) {
    const q = qrcode(0, 'M');
    q.addData(text);
    q.make();
    box.innerHTML = q.createSvgTag({ cellSize: 4, margin: 0, scalable: true });
  }
  return box;
}

// Shared: enroll an authenticator (QR + confirm) then show recovery codes
function enrollView(container, { secret, uri, confirm, after }) {
  const err = h('div', { class: 'err', role: 'alert' });
  const ce = codeEntry(async (code) => {
    err.textContent = '';
    try { const r = await confirm(code); document.removeEventListener('keydown', ce.onKey); showCodes(r.recovery); }
    catch (x) { err.textContent = x.message; }
  });
  document.addEventListener('keydown', ce.onKey);
  const showCodes = (codes) => container.replaceChildren(
    h('h2', {}, 'Recovery codes'),
    h('p', { class: 'muted small', style: { margin: 0 } }, 'Store these somewhere safe. Each one signs you in once if your phone is lost. They are not shown again.'),
    h('div', { class: 'card pad codes' }, codes.map((c) => h('span', {}, c))),
    h('button', { class: 'btn primary', onclick: after }, 'I have saved them'));
  container.replaceChildren(
    h('h2', {}, 'Scan with your authenticator app'), qrSvg(uri),
    h('div', { class: 'small muted' }, 'Or enter this key manually:'),
    h('div', { class: 'card pad mono', style: { wordBreak: 'break-all', fontSize: '14px' } }, secret.replace(/(.{4})/g, '$1 ').trim()),
    h('h2', { style: { marginTop: '8px' } }, 'Enter the 6-digit code it shows'), ce.boxes, ce.pad, err);
}

function viewSetup(v) {
  const s = S.setup || {};
  const wrap = h('div', { class: 'col', style: { gap: '16px' } });
  mount(v, h('div', { class: 'col', style: { gap: '18px', paddingTop: '24px' } },
    h('div', { class: 'col', style: { gap: '10px' } }, shield(), h('span', { class: 'eyebrow' }, 'First-run setup'), h('h1', {}, 'Create the admin account'),
      h('p', { class: 'muted', style: { margin: 0 } }, 'The 6-digit setup code is shown on the device display.')), wrap));

  // A device without NTP (setup access point) takes the browser's clock so authenticator codes work
  if (!s.clock) api('/api/setup/time', { epoch: Math.floor(Date.now() / 1000) }).catch(() => {});

  const err = h('div', { class: 'err', role: 'alert' });
  const code = h('input', { type: 'text', inputmode: 'numeric', autocomplete: 'off', maxlength: '6' });
  wrap.append(h('label', { class: 'field' }, 'Setup code (on the device display)', code));
  if (s.ap) {
    const ssid = h('input', { type: 'text', autocapitalize: 'none', autocorrect: 'off', spellcheck: 'false', list: 'nets', value: s.ssid || '' });
    const wp = h('input', Object.assign({ type: 'password' }, LITERAL));
    const wpInfo = h('span', { class: 'small muted' });
    const updInfo = () => { const v = cleanSecret(wp.value); const sp = (v.match(/ /g) || []).length; wpInfo.textContent = v.length ? v.length + ' characters' + (sp ? ', ' + sp + ' space' + (sp > 1 ? 's' : '') : '') + (v !== v.trim() ? ' - note: starts or ends with a space' : '') : ''; };
    wp.addEventListener('input', updInfo);
    const show = h('input', { type: 'checkbox', onchange: () => { wp.type = show.checked ? 'text' : 'password'; } });
    const nets = h('datalist', { id: 'nets' });
    const scanList = h('div', { class: 'card list' });
    const scan = async () => {
      scanList.replaceChildren(h('div', { class: 'pad small muted' }, 'Scanning 2.4 GHz networks...'));
      try {
        const r = await api('/api/setup/scan');
        nets.replaceChildren(...r.networks.map((n) => h('option', { value: n.ssid })));
        scanList.replaceChildren(...r.networks.sort((a, b) => b.rssi - a.rssi).map((n) => h('button', { type: 'button', class: 'item', onclick: () => { ssid.value = n.ssid; wp.focus(); } },
          h('span', { style: { flex: 1 } }, n.ssid), h('span', { class: 'small muted' }, n.security + ' · ch ' + n.ch + ' · ' + n.rssi + ' dBm'))));
        if (!r.networks.length) scanList.replaceChildren(h('div', { class: 'pad small muted' }, 'No 2.4 GHz networks found.'));
      } catch (x) { scanList.replaceChildren(h('div', { class: 'pad small err' }, x.message)); }
    };
    if (s.wifiError) wrap.append(h('div', { class: 'banner red' }, 'Could not join "' + (s.ssid || '') + '": ' + s.wifiError + '. Check the name and password, and that the network is 2.4 GHz.'));
    wrap.append(h('div', { class: 'banner' }, 'The device is in setup access-point mode. You can enter your Wi-Fi now (it reboots and joins it), or create the admin first.'),
      h('div', { class: 'row between' }, h('h2', {}, 'Networks in range'), h('button', { type: 'button', class: 'btn', style: { height: '36px' }, onclick: scan }, 'Scan')), scanList, nets,
      h('form', { class: 'card pad col', onsubmit: async (e) => {
        e.preventDefault();
        try { await api('/api/setup/wifi', { code: code.value, ssid: ssid.value, pass: cleanSecret(wp.value) }); toast('Saved. Rebooting onto your network...', 'ok'); }
        catch (x) { err.textContent = x.message; }
      } }, h('h2', {}, 'Wi-Fi'), h('label', { class: 'field' }, 'Network name (case-sensitive)', ssid), h('label', { class: 'field' }, 'Password (spaces are kept exactly)', wp), wpInfo,
      h('label', { class: 'check' }, show, 'Show password'),
      h('button', { class: 'btn', type: 'submit' }, 'Save Wi-Fi and reboot')));
  }
  const user = h('input', { type: 'text', autocapitalize: 'none', autocomplete: 'username' });
  const pass = h('input', { type: 'password', autocomplete: 'new-password', minlength: '10' });
  const pin = h('input', { type: 'password', inputmode: 'numeric', maxlength: '8' });
  wrap.append(h('form', { class: 'col', style: { gap: '14px' }, onsubmit: async (e) => {
    e.preventDefault();
    err.textContent = '';
    try {
      const r = await api('/api/setup/admin', { code: code.value.trim(), user: user.value.trim(), pass: pass.value, pin: pin.value });
      enrollView(wrap, { secret: r.secret, uri: r.uri, confirm: (c) => api('/api/setup/confirm', { code: c }),
        after: () => { S.setup.needed = false; location.hash = '#/login'; render(); } });
    } catch (x) { err.textContent = x.message; }
  } }, h('h2', {}, 'Admin account'), h('label', { class: 'field' }, 'Username', user),
  h('label', { class: 'field' }, 'Password (10+ characters)', pass), h('label', { class: 'field' }, 'Operator PIN (4-8 digits, asked when arming)', pin),
  h('button', { class: 'btn primary', type: 'submit' }, 'Continue'), err));
}

// ---------------------------------------------------------------------------------------------
// Home
// ---------------------------------------------------------------------------------------------
const MODES = {
  disarmed: ['DISARMED', C.green, 'rgba(61,214,140,.15)'], full: ['ARMED', C.blue, 'rgba(76,141,255,.18)'],
  stay: ['STAY', C.amber, 'rgba(240,162,59,.18)'], sleep: ['SLEEP', C.violet, 'rgba(180,140,255,.18)'],
};

const WIFI_LABEL = { 5: 'Excellent', 4: 'Good', 3: 'OK', 2: 'Weak', 1: 'Very weak' };
function wifiLevel(rssi) { return rssi >= -50 ? 5 : rssi >= -60 ? 4 : rssi >= -70 ? 3 : rssi >= -78 ? 2 : 1; }
function wifiColor(lvl) { return lvl >= 4 ? C.green : lvl >= 3 ? C.amber : C.red; }
let wifiMode = 0;  // 0 bars, 1 dBm, 2 label
try { wifiMode = +localStorage.getItem('wifiMode') || 0; } catch (e) {}

function wifiIndicator(rssi) {
  const el = h('span', { role: 'button', tabindex: '0', title: 'Signal ' + (rssi | 0) + ' dBm — click to change',
    style: { cursor: 'pointer', display: 'inline-flex', alignItems: 'center', gap: '5px', userSelect: 'none' } });
  const render = () => {
    el.replaceChildren();
    if (!rssi) { el.append(h('span', { class: 'muted mono' }, '—')); return; }
    const lvl = wifiLevel(rssi);
    if (wifiMode === 0) {
      const bars = h('span', { style: { display: 'inline-flex', alignItems: 'flex-end', gap: '2px', height: '13px' } });
      for (let i = 1; i <= 5; i++) bars.append(h('span', { style: { width: '3px', borderRadius: '1px', height: (3 + i * 2) + 'px', background: i <= lvl ? wifiColor(lvl) : 'rgba(255,255,255,.18)' } }));
      el.append(bars);
    } else if (wifiMode === 1) {
      el.append(h('span', { class: 'muted mono' }, rssi + ' dBm'));
    } else {
      el.append(h('span', { class: 'dot', style: { background: wifiColor(lvl) } }), h('span', { class: 'small' }, WIFI_LABEL[lvl]));
    }
  };
  const cycle = () => { wifiMode = (wifiMode + 1) % 3; try { localStorage.setItem('wifiMode', wifiMode); } catch (e) {} render(); };
  el.onclick = cycle;
  el.onkeydown = (e) => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); cycle(); } };
  render();
  return el;
}

function linkPill(st) {
  const ok = st.link.state === 'online';
  const label = ok ? 'Panel online' : st.link.state === 'released' ? 'Port released' : 'Panel ' + st.link.state.replace('_', ' ');
  return h('div', { class: 'pill' }, h('span', { class: 'dot', style: { background: ok ? C.green : C.amber } }), label,
    wifiIndicator(st.wifi.rssi));
}

function zoneChip(z) {
  if (z.alarm) return h('span', { class: 'chip alarm' }, 'Alarm');
  if (z.tamper) return h('span', { class: 'chip tamper' }, 'Tamper');
  if (z.bypassed) return h('span', { class: 'chip byp' }, 'Bypassed');
  if (z.open) return h('span', { class: 'chip open' }, 'Open');
  return h('span', { class: 'chip' }, 'Closed');
}

function zoneSheet(z) {
  openSheet(h('div', { class: 'row between' }, h('h2', { style: { fontSize: '17px' } }, 'Zone ' + z.id + ' · ' + z.name),
    h('button', { class: 'btn', style: { height: '36px' }, 'aria-label': 'Close', onclick: closeSheet }, '✕')),
  h('div', { class: 'card' }, h('div', { class: 'kv' }, h('span', {}, 'State'), h('span', {}, zoneChip(z))),
    h('div', { class: 'kv' }, h('span', {}, 'Room'), h('span', {}, z.room || '-')),
    h('div', { class: 'kv' }, h('span', {}, 'Definition'), h('span', {}, z.def)),
    h('div', { class: 'kv' }, h('span', {}, 'Partition'), h('span', {}, 'P' + z.partition)),
    h('div', { class: 'kv' }, h('span', {}, 'Logging'), h('span', {}, z.effPolicy))),
  z.bypassable ? h('button', { class: 'btn warn', onclick: async () => {
    closeSheet();
    if (await withPin((z.bypassed ? 'Un-bypass ' : 'Bypass ') + z.name, (pin) => api('/api/bypass', { zone: z.id, pin }))) toast(z.bypassed ? 'Bypass removed' : 'Zone bypassed', 'ok');
  } }, z.bypassed ? 'Remove bypass' : 'Bypass zone') : h('p', { class: 'small muted' }, 'The panel does not allow bypassing this zone.'));
}

function viewHome(v) {
  const st = S.state;
  const parts = st.partitions.length ? st.partitions : [{ id: 1, name: 'Partition 1', mode: 'disarmed' }];
  if (!parts.find((p) => p.id === S.part)) S.part = parts[0].id;
  const p = parts.find((x) => x.id === S.part);
  const online = st.link.state === 'online';
  const [label, color, glow] = !online ? ['NO LINK', C.muted, 'rgba(154,163,175,.15)'] : p.alarm ? ['ALARM', C.red, 'rgba(229,72,77,.25)'] : MODES[p.mode] || MODES.disarmed;
  const pz = st.zones.filter((z) => z.partition === p.id);
  const open = pz.filter((z) => z.open).length, byp = pz.filter((z) => z.bypassed).length;
  let sub = p.exit ? 'Exit delay running' : p.entry ? 'Entry delay - disarm now' : p.mode === 'disarmed'
    ? (p.ready ? 'Ready to arm' : 'Not ready · ' + open + ' zone' + (open === 1 ? '' : 's') + ' open')
    : p.mode === 'stay' ? 'Perimeter armed' : p.mode === 'sleep' ? 'Night mode' : 'All zones armed';
  if (p.memory) sub += ' · alarm in memory';
  if (!online) sub = st.link.state === 'released' ? 'Serial port released for BabyWare / PAI' : st.link.state === 'auth_failed' ? 'Panel rejected the PC password (Settings › System)' : 'Not connected to the panel - check the serial wiring';

  const DONE = { full: 'Armed (Away)', stay: 'Armed (Stay)', sleep: 'Armed (Night)', disarmed: 'Disarmed' };
  const act = (mode, title) => withPin(title, (pin) => api('/api/arm', { partition: p.id, mode, pin })).then((ok) => ok && toast(DONE[mode] || 'Done', 'ok'));
  const btn = (mode, text, hint) => h('button', { class: 'arm' + (online && p.mode === mode ? ' on' : ''), disabled: !online,
    onclick: () => p.mode !== mode && act(mode, text) }, text, h('small', {}, hint));

  const homeZones = pz.filter((z) => z.home);
  mount(v, 
    h('header', { class: 'top' }, h('div', { class: 'col', style: { gap: '2px' } }, h('span', { class: 'eyebrow' }, 'Partition ' + p.id), h('h1', {}, p.name)), linkPill(st)),
    parts.length > 1 ? h('div', { class: 'chips', style: { marginTop: '12px' } }, parts.map((x) =>
      h('button', { class: x.id === S.part ? 'on' : '', onclick: () => { S.part = x.id; render(); } }, x.name))) : null,
    h('section', { class: 'card status' },
      h('div', { class: 'row', style: { gap: '12px' } }, h('span', { class: 'dot', style: { width: '14px', height: '14px', background: color, boxShadow: '0 0 0 6px ' + glow } }),
        h('span', { class: 'big', style: { color } }, label)),
      h('p', { style: { margin: 0, color: '#C3C9D2', fontSize: '14px' } }, sub),
      h('div', { class: 'row small muted mono', style: { gap: '16px', flexWrap: 'wrap' } },
        online ? [h('span', {}, st.troubles.length ? st.troubles.join(', ') : 'No troubles'), h('span', {}, 'Battery ' + st.power.battery + ' V')] : h('span', {}, 'Panel state unknown'))),
    h('section', { class: 'grid2' }, btn('full', 'Full arm', 'Away'), btn('stay', 'Stay', 'At home'), btn('sleep', 'Sleep', 'Night'), btn('disarmed', 'Disarm', 'PIN required')),
    p.memory ? h('button', { class: 'btn', style: { marginTop: '10px', width: '100%' },
      onclick: () => withPin('Clear alarm memory', (pin) => api('/api/clear-memory', { partition: p.id, pin })).then((ok) => ok && toast('Alarm memory cleared', 'ok')) }, 'Clear alarm memory') : null,
    h('section', {}, h('div', { class: 'row between' }, h('h2', {}, 'Zones'),
      h('span', { class: 'small', style: { color: open || byp ? C.amber : C.muted } }, open + ' open · ' + byp + ' bypassed')),
    h('div', { class: 'card list' }, homeZones.length ? homeZones.map((z) => h('button', { class: 'item', onclick: () => zoneSheet(z) },
      h('span', { class: 'mono small muted', style: { width: '22px' } }, pad2(z.id)), h('span', { style: { flex: 1 } }, z.name), zoneChip(z)))
      : h('div', { class: 'pad muted small' }, online ? 'No zones selected for Home (Settings › Zones).' : 'Waiting for the panel...'))),
    st.pgms.length ? h('section', { class: 'grid2' }, st.pgms.map((o) => h('button', { class: 'btn', style: { display: 'flex', justifyContent: 'space-between', alignItems: 'center', fontWeight: 500, borderColor: o.on ? C.blue : null },
      onclick: () => withPin((o.on ? 'Turn off ' : 'Turn on ') + o.name, (pin) => api('/api/pgm', { pgm: o.id, on: o.pulse ? true : !o.on, pin })) },
    h('span', {}, o.name), h('span', { class: 'small muted' }, o.pulse ? 'Pulse' : o.on ? 'On' : 'Off')))) : null);
}

// ---------------------------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------------------------
const CAT_COLOR = { alarm: C.red, arm: C.blue, zone: C.amber, trouble: C.violet, system: C.muted, web: '#8DB6FF' };

async function loadEvents(more) {
  const before = more && S.events.length ? S.events[S.events.length - 1].seq : 0;
  const cat = S.eventsCat === 'all' ? '' : S.eventsCat;
  const r = await api('/api/events?limit=50&cat=' + cat + (before ? '&before=' + before : ''));
  S.events = more ? S.events.concat(r.events) : r.events;
  S.eventsDone = r.events.length < 50;
  S.eventsCount = r.count;
  S.eventsLoadedFor = S.eventsCat;
}

async function viewEvents(v) {
  if (S.eventsLoadedFor !== S.eventsCat) { try { await loadEvents(false); } catch (e) { toast(e.message, 'error'); } }
  const chips = [['all', 'All'], ['alarm', 'Alarms'], ['arm', 'Arming'], ['zone', 'Zones'], ['trouble', 'Troubles'], ['web', 'Web']];
  const list = h('div', { class: 'col', style: { gap: '4px' } });
  let day = '';
  const shown = S.events.filter((e) => S.eventsCat === 'all' || e.cat === S.eventsCat);
  for (const e of shown) {
    const d = e.ts ? fmtDay(e.ts) : 'Unknown time';
    if (d !== day) { list.append(h('h2', { class: 'day' }, d)); day = d; }
    list.append(h('div', { class: 'ev' }, h('span', { class: 't' }, e.ts ? fmtTime(e.ts) : '--:--'),
      h('span', { class: 'dot', style: { background: CAT_COLOR[e.cat] || C.muted } }),
      h('div', { class: 'b' }, h('span', { style: { fontSize: '14px', fontWeight: 500 } }, e.text),
        h('span', { class: 'small muted' }, [e.zone ? 'Zone ' + pad2(e.zone) : null, e.partition ? 'P' + e.partition : null, e.web ? 'via web' : null].filter(Boolean).join(' · ') || e.cat))));
  }
  if (!shown.length) list.append(h('p', { class: 'muted' }, 'No events yet.'));
  mount(v, 
    h('header', { class: 'top' }, h('div', { class: 'col', style: { gap: '2px' } }, h('span', { class: 'eyebrow' }, 'Live from panel'), h('h1', {}, 'Events'))),
    h('div', { class: 'chips', style: { marginTop: '12px' } }, chips.map(([id, l]) => h('button', { class: S.eventsCat === id ? 'on' : '',
      onclick: () => { S.eventsCat = id; render(); } }, l))),
    h('div', { class: 'card pad small row between', style: { marginTop: '10px' } }, h('span', { class: 'muted' }, 'Stored on the device: ' + (S.eventsCount || 0) + ' of 2000'),
      h('span', { class: 'dot', style: { background: S.wsOk ? C.green : C.amber }, title: S.wsOk ? 'Live' : 'Polling' })),
    list,
    !S.eventsDone && shown.length ? h('button', { class: 'btn', style: { width: '100%', marginTop: '12px' }, onclick: async () => { await loadEvents(true); render(); } }, 'Load older') : null);
}

// ---------------------------------------------------------------------------------------------
// Statistics
// ---------------------------------------------------------------------------------------------
function bucketName(period, i, n, today) {
  const t = new Date(today.y, today.m - 1, today.d);
  if (period === 'day') return pad2(i) + ':00';
  if (period === 'year') { const d = new Date(today.y, today.m - 1 - (n - 1 - i), 1); return d.toLocaleDateString(undefined, { month: 'short', year: 'numeric' }); }
  const d = new Date(t.getTime() - (n - 1 - i) * 86400000);
  return d.toLocaleDateString(undefined, { weekday: 'short', day: 'numeric', month: 'short' });
}

async function viewStats(v) {
  const st = S.stats;
  let r;
  try { r = await api('/api/stats?period=' + st.period + '&zone=' + st.zone); } catch (e) { return toast(e.message, 'error'); }
  if (route() !== 'stats') return;
  const periods = [['day', 'Today'], ['week', '7 days'], ['month', '30 days'], ['year', '12 months']];
  const max = Math.max(1, ...r.zones.map((z) => z.count));
  const vmax = Math.max(1, ...r.buckets);
  const n = r.buckets.length;
  const sel = st.pick != null && st.pick < n ? st.pick : null;
  const zname = st.zone ? (r.zones.find((z) => z.id === st.zone) || {}).name : 'All zones';
  const readout = sel != null ? bucketName(st.period, sel, n, r.today) + ' · ' + r.buckets[sel] + ' triggers' : 'Peak ' + vmax + ' · tap a bar for its count';
  const unit = st.period === 'day' ? 'per hour' : st.period === 'year' ? 'per month' : 'per day';
  const axis = [0, Math.floor((n - 1) / 2), n - 1].map((i) => st.period === 'day' ? pad2(i) + 'h' : bucketName(st.period, i, n, r.today).replace(/^\w+,? /, ''));
  mount(v, 
    h('header', { class: 'top' }, h('div', { class: 'col', style: { gap: '2px' } }, h('span', { class: 'eyebrow' }, 'Sensor triggers'), h('h1', {}, 'Statistics'))),
    !r.clock ? h('div', { class: 'banner', style: { marginTop: '12px' } }, 'The device clock is not set yet, so triggers are not being counted.') : null,
    h('div', { class: 'seg card', style: { gridTemplateColumns: 'repeat(4,1fr)', marginTop: '12px' } }, periods.map(([id, l]) =>
      h('button', { class: st.period === id ? 'on' : '', onclick: () => { st.period = id; st.pick = null; render(); } }, l))),
    h('div', { class: 'grid3', style: { marginTop: '12px' } },
      h('div', { class: 'card tile' }, h('span', { class: 'small muted' }, 'Triggers'), h('b', {}, r.total.toLocaleString())),
      h('div', { class: 'card tile' }, h('span', { class: 'small muted' }, 'Busiest zone'), h('span', { style: { fontWeight: 600, fontSize: '14px' } }, r.busiest)),
      h('div', { class: 'card tile' }, h('span', { class: 'small muted' }, 'While armed'), h('b', {}, r.armed.toLocaleString()))),
    h('section', {}, h('div', { class: 'row between' }, h('h2', {}, 'Triggers per zone'), h('span', { class: 'small muted' }, 'Tap a zone for its timeline')),
      h('div', { class: 'card', style: { padding: '4px 0' } },
        h('button', { class: 'item', style: { background: st.zone === 0 ? '#1D222B' : null }, onclick: () => { st.zone = 0; st.pick = null; render(); } },
          h('span', { style: { flex: 1, fontWeight: st.zone === 0 ? 600 : 400, fontSize: '13px' } }, 'All zones'), h('span', { class: 'mono small' }, r.total)),
        r.zones.map((z) => h('button', { class: 'item', style: { flexDirection: 'column', alignItems: 'stretch', gap: '6px', background: st.zone === z.id ? '#1D222B' : null },
          onclick: () => { st.zone = z.id; st.pick = null; render(); } },
        h('span', { class: 'row between', style: { fontSize: '13px' } }, h('span', { style: { fontWeight: st.zone === z.id ? 600 : 400 } }, z.name), h('span', { class: 'mono', style: { color: '#C3C9D2' } }, z.count.toLocaleString())),
        h('span', { class: 'meter' }, h('span', { style: { width: Math.max(2, z.count / max * 100) + '%' } })))))),
    h('section', {}, h('div', { class: 'row between' }, h('h2', {}, zname), h('span', { class: 'small muted' }, unit)),
      h('div', { class: 'card pad col' }, h('div', { class: 'small', style: { color: '#C3C9D2', minHeight: '20px' } }, readout),
        h('div', { class: 'bars', role: 'img', 'aria-label': zname + ' triggers ' + unit }, r.buckets.map((b, i) => h('button', { class: sel === i ? 'sel' : '',
          'aria-label': bucketName(st.period, i, n, r.today) + ': ' + b, onclick: () => { st.pick = i; render(); } }, h('span', { style: { height: (b / vmax * 100) + '%' } })))),
        h('div', { class: 'row between small muted mono' }, axis.map((a) => h('span', {}, a)))),
      h('p', { class: 'small muted', style: { margin: 0 } }, 'Counted on the device for every zone, whatever its logging policy. One trigger = one open or motion event.'),
      h('a', { class: 'btn', style: { display: 'flex', alignItems: 'center', justifyContent: 'center' }, href: '/api/stats.csv?period=' + st.period, download: 'zone-triggers.csv' }, 'Export CSV')));
}

// ---------------------------------------------------------------------------------------------
// Settings hub
// ---------------------------------------------------------------------------------------------
const isAdmin = () => S.state && S.state.me && S.state.me.role === 'admin';
function navRow(href, text, right, rightColor) {
  return h('a', { class: 'item', href }, h('span', { style: { flex: 1 } }, text), h('span', { class: 'small', style: { color: rightColor || C.muted } }, (right || '') + ' ›'));
}

function viewSettings(v) {
  const st = S.state;
  const enabled = st.zones.length;
  const released = st.link.state === 'released';
  mount(v, 
    h('header', { class: 'top' }, h('div', { class: 'col', style: { gap: '2px' } }, h('span', { class: 'eyebrow' }, 'ESP32 bridge · ' + st.fw), h('h1', {}, 'Settings'))),
    h('section', {}, h('div', { class: 'card list' },
      navRow('#/zones', 'Zones, partitions & outputs', enabled + ' zones'),
      navRow('#/security', 'Security & users', st.me.name),
      isAdmin() ? navRow('#/system', 'System, Wi-Fi, MQTT & firmware') : null,
      isAdmin() ? navRow('#/log', 'Device log (serial output)') : null,
      navRow('#/diagnostics', 'Diagnostics & device info', st.link.state === 'online' ? 'All OK' : st.link.state, st.link.state === 'online' ? C.green : C.amber))),
    h('section', {}, h('h2', {}, 'Panel link'), h('div', { class: 'card' },
      h('div', { class: 'kv' }, h('span', {}, 'Panel'), h('span', {}, st.link.model + ' · fw ' + st.link.fw)),
      h('div', { class: 'kv' }, h('span', {}, 'Session'), h('span', { style: { color: st.link.state === 'online' ? C.green : C.amber } }, st.link.state.replace('_', ' '))),
      released ? h('div', { class: 'kv' }, h('span', {}, 'Released for'), h('span', {}, Math.max(0, Math.round(st.link.releaseLeft / 60)) + ' min more')) : null),
    isAdmin() && !released ? h('button', { class: 'btn warn', onclick: async () => {
      const ok = await withPin('Release the serial port for 15 min', async (pin) => {
        const r = await api('/api/panel/release', { minutes: 15, pin });
        toast('Released. Serial bridge on TCP port ' + r.bridgePort + ' from your IP only.', 'ok');
      });
      if (ok) render();
    } }, 'Release port for BabyWare / PAI') : null,
    released ? h('button', { class: 'btn', onclick: () => withPin('Reconnect to panel', (pin) => api('/api/panel/reconnect', { pin })) }, 'Take the port back now') : null),
    h('section', {}, h('button', { class: 'btn', onclick: async () => { await api('/api/logout', {}); goLogin(); } }, 'Sign out')));
}

// ---------------------------------------------------------------------------------------------
// Zones, partitions & outputs
// ---------------------------------------------------------------------------------------------
function seg(options, value, onPick) {
  return h('div', { class: 'seg', style: { gridTemplateColumns: 'repeat(' + options.length + ',1fr)' } }, options.map(([id, l]) =>
    h('button', { type: 'button', class: id === value ? 'on' : '', 'aria-pressed': String(id === value), onclick: () => onPick(id) }, l)));
}
function switchBtn(on, label, onToggle) {
  return h('button', { type: 'button', class: 'switch', role: 'switch', 'aria-checked': String(!!on), 'aria-label': label, onclick: onToggle });
}

async function viewZones(v) {
  let cfg;
  try { cfg = await api('/api/config'); } catch (e) { return toast(e.message, 'error'); }
  if (route() !== 'zones') return;
  const admin = isAdmin();
  const zones = cfg.zones.filter((z) => z.enabled);
  const filter = S.zoneFilter || 'all';
  const save = async (path, body) => { try { await api(path, body); toast('Saved', 'ok'); render(); } catch (e) { toast(e.message, 'error'); } };

  const editZone = (z) => {
    const st = { group: z.group, policy: z.policy, home: z.home };
    const name = h('input', { type: 'text', value: z.name, placeholder: z.panelName, maxlength: '24' });
    const room = h('input', { type: 'text', value: z.room, maxlength: '24' });
    const groupBox = h('div'), polBox = h('div'), homeBox = h('div');
    const draw = () => {
      groupBox.replaceChildren(seg([['perimeter', 'Perimeter'], ['interior', 'Interior'], ['24h', '24 h']], st.group, (g) => { st.group = g; draw(); }));
      polBox.replaceChildren(seg([['group', 'Group default'], ['always', 'Always'], ['armed', 'Armed'], ['full', 'Full'], ['never', 'Never']], st.policy, (p) => { st.policy = p; draw(); }));
      homeBox.replaceChildren(switchBtn(st.home, 'Show on Home', () => { st.home = !st.home; draw(); }));
    };
    draw();
    openSheet(h('div', { class: 'row between' }, h('h2', { style: { fontSize: '17px' } }, 'Zone ' + z.id), h('button', { class: 'btn', style: { height: '36px' }, 'aria-label': 'Close', onclick: closeSheet }, '✕')),
      h('label', { class: 'field' }, 'Display name', name), h('label', { class: 'field' }, 'Room', room),
      h('div', { class: 'col' }, h('span', { class: 'small muted' }, 'Group (sets the default logging policy)'), groupBox),
      h('div', { class: 'col' }, h('span', { class: 'small muted' }, 'History logging (open/close events)'), polBox),
      h('div', { class: 'row between' }, h('span', {}, 'Show on Home'), homeBox),
      h('div', { class: 'card', style: { background: '#0D1015' } }, h('div', { class: 'kv' }, h('span', {}, 'Panel label'), h('span', {}, z.panelName)),
        h('div', { class: 'kv' }, h('span', {}, 'Definition'), h('span', {}, z.def)), h('div', { class: 'kv' }, h('span', {}, 'Partition'), h('span', {}, 'P' + z.partition)),
        h('div', { class: 'kv' }, h('span', {}, 'Bypass allowed'), h('span', {}, z.bypassable ? 'Yes' : 'No'))),
      admin ? h('button', { class: 'btn primary', onclick: () => { closeSheet(); save('/api/config/zone', { id: z.id, name: name.value, room: room.value, group: st.group, policy: st.policy, home: st.home }); } }, 'Save')
        : h('p', { class: 'small muted' }, 'Only an admin can change zone settings.'));
  };

  const editPgm = (o) => {
    const st = { pulse: o.pulse, show: o.show };
    const name = h('input', { type: 'text', value: o.name, placeholder: o.panelName, maxlength: '24' });
    const secs = h('input', { type: 'number', min: '1', max: '60', value: o.pulseSec });
    const modeBox = h('div'), showBox = h('div');
    const draw = () => {
      modeBox.replaceChildren(seg([[false, 'Latched'], [true, 'Pulse']], st.pulse, (p) => { st.pulse = p; draw(); }));
      showBox.replaceChildren(switchBtn(st.show, 'Show on Home', () => { st.show = !st.show; draw(); }));
    };
    draw();
    openSheet(h('h2', { style: { fontSize: '17px' } }, 'Output ' + o.id), h('label', { class: 'field' }, 'Name', name), modeBox,
      h('label', { class: 'field' }, 'Pulse length (seconds)', secs), h('div', { class: 'row between' }, h('span', {}, 'Show on Home'), showBox),
      h('button', { class: 'btn primary', onclick: () => { closeSheet(); save('/api/config/pgm', { id: o.id, name: name.value, pulse: st.pulse, pulseSec: +secs.value, show: st.show }); } }, 'Save'));
  };

  const shown = zones.filter((z) => filter === 'all' || z.partition === +filter);
  mount(v, 
    h('header', { class: 'col', style: { gap: '6px' } }, h('a', { href: '#/settings', class: 'small' }, '‹ Settings'), h('h1', {}, 'Zones & partitions')),
    h('div', { class: 'banner', style: { marginTop: '12px' } }, 'Names, rooms, visibility and logging are stored on the ESP. Panel programming (definitions, delays, partition assignment) is read-only here.'),
    h('section', {}, h('h2', {}, 'Partitions'), h('div', { class: 'grid2' }, cfg.partitions.map((p) => {
      const inp = h('input', { type: 'text', value: p.name, placeholder: p.panelName, 'aria-label': 'Partition ' + p.id + ' name', disabled: !admin,
        onchange: () => save('/api/config/partition', { id: p.id, name: inp.value }) });
      return h('div', { class: 'card pad col' }, h('span', { class: 'small muted mono' }, 'P' + p.id + ' · panel: ' + (p.panelName || '-')), inp,
        h('span', { class: 'small', style: { color: '#C3C9D2' } }, zones.filter((z) => z.partition === p.id).length + ' zones'));
    }))),
    h('section', {}, h('div', { class: 'row between' }, h('h2', {}, 'Zones'), h('span', { class: 'small muted' }, zones.length + ' of 32 enabled on panel')),
      h('div', { class: 'chips' }, [['all', 'All'], ['1', cfg.partitions[0].name || 'P1'], ['2', cfg.partitions[1].name || 'P2']].map(([id, l]) =>
        h('button', { class: filter === id ? 'on' : '', onclick: () => { S.zoneFilter = id; render(); } }, l))),
      h('div', { class: 'card list' }, shown.map((z) => h('button', { class: 'item', onclick: () => editZone(z) },
        h('span', { class: 'mono small muted', style: { width: '22px' } }, pad2(z.id)),
        h('span', { class: 'col', style: { flex: 1, gap: '2px' } }, h('span', { style: { fontWeight: 500 } }, z.name || z.panelName), h('span', { class: 'small muted' }, (z.room || 'No room') + ' · ' + z.def)),
        h('span', { class: 'chip' }, z.group), h('span', { class: 'muted' }, '›'))))),
    h('section', {}, h('h2', {}, 'Outputs (PGM)'), h('div', { class: 'card list' }, cfg.pgms.slice(0, 8).map((o) => h('button', { class: 'item', disabled: !admin, onclick: () => editPgm(o) },
      h('span', { class: 'mono small muted', style: { width: '22px' } }, pad2(o.id)),
      h('span', { class: 'col', style: { flex: 1, gap: '2px' } }, h('span', {}, o.name || o.panelName), h('span', { class: 'small muted' }, (o.pulse ? 'Pulse ' + o.pulseSec + ' s' : 'Latched') + (o.show ? ' · on Home' : ''))),
      h('span', { class: 'muted' }, '›'))))),
    h('section', {}, h('button', { class: 'btn', onclick: async () => { await api('/api/panel/reload', {}); toast('Reloading names from the panel...', 'ok'); } }, 'Reload names from panel')));
}

// ---------------------------------------------------------------------------------------------
// Security & users
// ---------------------------------------------------------------------------------------------
function showCodesSheet(codes) {
  openSheet(h('h2', {}, 'New recovery codes'), h('p', { class: 'small muted', style: { margin: 0 } }, 'The old codes no longer work. Store these somewhere safe.'),
    h('div', { class: 'card pad codes' }, codes.map((c) => h('span', {}, c))), h('button', { class: 'btn primary', onclick: closeSheet }, 'Done'));
}

async function viewSecurity(v) {
  let sec;
  try { sec = await api('/api/security'); } catch (e) { return toast(e.message, 'error'); }
  if (route() !== 'security') return;
  const me = sec.users.find((u) => u.me) || {};
  const changePw = () => {
    const o = h('input', { type: 'password', autocomplete: 'current-password' }), n = h('input', { type: 'password', autocomplete: 'new-password' });
    const err = h('div', { class: 'err' });
    openSheet(h('h2', {}, 'Change password'), h('label', { class: 'field' }, 'Current password', o), h('label', { class: 'field' }, 'New password (10+ characters)', n), err,
      h('button', { class: 'btn primary', onclick: async () => { try { await api('/api/security/password', { old: o.value, new: n.value }); closeSheet(); toast('Password changed', 'ok'); } catch (e) { err.textContent = e.message; } } }, 'Change password'));
  };
  const changePin = async () => {
    const oldPin = await askPin('Current PIN');
    if (!oldPin) return;
    const newPin = await askPin('New PIN');
    if (!newPin) return;
    try { await api('/api/security/pin', { pin: oldPin, newPin }); toast('PIN changed', 'ok'); } catch (e) { toast(e.message, 'error'); }
  };
  const addUser = () => {
    const name = h('input', { type: 'text', autocapitalize: 'none' }), pass = h('input', { type: 'password' }), upin = h('input', { type: 'password', inputmode: 'numeric' });
    const st = { role: 'operator' };
    const roleBox = h('div');
    const draw = () => roleBox.replaceChildren(seg([['operator', 'Operator'], ['admin', 'Admin']], st.role, (r) => { st.role = r; draw(); }));
    draw();
    const err = h('div', { class: 'err' });
    const body = h('div', { class: 'col', style: { gap: '14px' } }, h('h2', {}, 'Add user'), h('label', { class: 'field' }, 'Username', name),
      h('label', { class: 'field' }, 'Password (10+ characters)', pass), h('label', { class: 'field' }, 'Their operator PIN (4-8 digits)', upin), roleBox, err,
      h('button', { class: 'btn primary', onclick: async () => {
        const pin = await askPin('Your PIN to add a user');
        if (!pin) return;
        try {
          const r = await api('/api/users/add', { user: name.value.trim(), pass: pass.value, userPin: upin.value, role: st.role, pin });
          const c = h('div', { class: 'col', style: { gap: '14px' } });
          openSheet(c);
          enrollView(c, { secret: r.secret, uri: r.uri, confirm: (code) => api('/api/users/confirm', { idx: r.idx, code }), after: () => { closeSheet(); render(); } });
        } catch (e) { openSheet(body); err.textContent = e.message; }
      } }, 'Continue to authenticator setup'));
    openSheet(body);
  };
  mount(v, 
    h('header', { class: 'col', style: { gap: '6px' } }, h('a', { href: '#/settings', class: 'small' }, '‹ Settings'), h('h1', {}, 'Security')),
    h('section', {}, h('h2', {}, 'My account'), h('div', { class: 'card' },
      h('div', { class: 'kv' }, h('span', {}, 'Signed in as'), h('span', {}, me.name + ' · ' + me.role)),
      h('div', { class: 'kv' }, h('span', {}, 'Two-factor (TOTP)'), h('span', { style: { color: C.green } }, 'Enabled')),
      h('div', { class: 'kv' }, h('span', {}, 'Recovery codes'), h('span', {}, me.recoveryLeft + ' left')),
      h('div', { class: 'kv' }, h('span', {}, 'Trusted devices'), h('span', {}, String(me.trustedDevices))),
      h('div', { class: 'kv' }, h('span', {}, 'Sign-in lockout'), h('span', {}, sec.lockout))),
    h('div', { class: 'grid2' }, h('button', { class: 'btn', onclick: changePw }, 'Change password'), h('button', { class: 'btn', onclick: changePin }, 'Change PIN'),
      h('button', { class: 'btn', onclick: () => withPin('New recovery codes', async (pin) => showCodesSheet((await api('/api/security/recovery', { pin })).recovery)) }, 'New recovery codes'),
      h('button', { class: 'btn', onclick: async () => { await api('/api/security/forget-devices', {}); toast('Trusted devices forgotten', 'ok'); render(); } }, 'Forget devices'))),
    h('section', {}, h('h2', {}, 'Active sessions'), h('div', { class: 'card list' }, sec.sessions.map((s) => h('div', { class: 'kv' },
      h('span', {}, s.user + ' · ' + s.ip + (s.current ? ' (this device)' : '')), h('span', {}, ago(Math.max(0, Math.floor(Date.now() / 1000) - s.lastSeen)))))),
    h('button', { class: 'btn', onclick: async () => { await api('/api/security/logout-all', { everyone: isAdmin() }); goLogin(); } }, isAdmin() ? 'Sign out all devices (everyone)' : 'Sign out all my devices')),
    isAdmin() ? h('section', {}, h('div', { class: 'row between' }, h('h2', {}, 'Users'), h('span', { class: 'small muted' }, sec.users.length + ' of 4')),
      h('div', { class: 'card list' }, sec.users.map((u) => h('div', { class: 'item' }, h('span', { class: 'col', style: { flex: 1, gap: '2px' } }, h('span', {}, u.name),
        h('span', { class: 'small muted' }, u.role + ' · ' + u.recoveryLeft + ' recovery codes left')),
      u.me ? h('span', { class: 'small muted' }, 'you') : h('button', { class: 'btn danger', style: { height: '36px' },
        onclick: () => withPin('Delete user ' + u.name, async (pin) => { await api('/api/users/delete', { idx: u.idx, pin }); toast('User deleted', 'ok'); render(); }) }, 'Delete')))),
      sec.users.length < 4 ? h('button', { class: 'btn', onclick: addUser }, 'Add user') : null) : null);
}

// ---------------------------------------------------------------------------------------------
// System (admin)
// ---------------------------------------------------------------------------------------------
async function viewSystem(v) {
  let s;
  try { s = await api('/api/system'); } catch (e) { return toast(e.message, 'error'); }
  if (route() !== 'system') return;
  const f = {};
  const field = (key, label, type, extra) => { f[key] = h('input', Object.assign({ type: type || 'text', value: s[key] != null ? s[key] : '' }, extra || {})); return h('label', { class: 'field' }, label, f[key]); };
  const flags = { mqttEnabled: s.mqttEnabled, syncPanelClock: s.syncPanelClock, bridgeAllowed: s.bridgeAllowed,
    tgEnabled: s.tgEnabled, tgArm: s.tgArm, tgAlarm: s.tgAlarm, tgTrouble: s.tgTrouble };
  const tg = { perim: s.tgPerim || 0, interior: s.tgInterior || 0 };
  const triRow = (label, key) => { const box = h('div'); const draw = () => box.replaceChildren(seg([[0, 'Off'], [1, 'When armed'], [2, 'Always']], tg[key], (m) => { tg[key] = m; draw(); })); draw(); return h('div', { class: 'col', style: { gap: '6px' } }, h('span', { class: 'small muted' }, label), box); };
  const flagRow = (key, label) => { const box = h('div'); const draw = () => box.replaceChildren(switchBtn(flags[key], label, () => { flags[key] = !flags[key]; draw(); })); draw(); return h('div', { class: 'row between' }, h('span', {}, label), box); };
  const err = h('div', { class: 'err' });
  const saveAll = () => withPin('Save system settings', async (pin) => {
    const body = { pin, hostname: f.hostname.value, ssid: f.ssid.value, tz: f.tz.value, ntp: f.ntp.value, mqttHost: f.mqttHost.value, mqttPort: +f.mqttPort.value,
      mqttUser: f.mqttUser.value, mqttBase: f.mqttBase.value, mqttEnabled: flags.mqttEnabled, syncPanelClock: flags.syncPanelClock, bridgeAllowed: flags.bridgeAllowed };
    if (f.wifiPass.value) body.wifiPass = cleanSecret(f.wifiPass.value);
    body.ssid2 = f.ssid2.value;
    if (f.wifiPass2.value) body.wifiPass2 = cleanSecret(f.wifiPass2.value);
    if (f.mqttPass.value) body.mqttPass = f.mqttPass.value;
    body.loginMode = f._loginMode ? f._loginMode() : (s.loginMode || 0);
    if (f.pcPassword.value) body.pcPassword = f.pcPassword.value;
    body.tgEnabled = flags.tgEnabled; body.tgChat = f.tgChat.value; body.tgPerim = tg.perim; body.tgInterior = tg.interior;
    body.tgArm = flags.tgArm; body.tgAlarm = flags.tgAlarm; body.tgTrouble = flags.tgTrouble;
    if (f.tgToken.value) body.tgToken = f.tgToken.value.trim();
    const r = await api('/api/system', body);
    toast(r.reboot ? 'Saved. Rebooting to join Wi-Fi...' : 'Saved', 'ok');
  });

  const upload = (target) => {
    const file = h('input', { type: 'file', accept: '.bin' });
    const hint = h('p', { class: 'small muted', style: { margin: 0 } }, target === 'fs' ? 'Use littlefs.bin (384 KB). Note: replaces stored events, statistics and zone names/rooms.' : 'Use firmware.bin (not full-image.bin).');
    const code = h('input', { type: 'text', inputmode: 'numeric', maxlength: '6', autocomplete: 'one-time-code' });
    const status = h('div', { class: 'small muted' });
    openSheet(h('h2', {}, target === 'fs' ? 'Update web UI (littlefs.bin)' : 'Update firmware (firmware.bin)'),
      h('label', { class: 'field' }, 'File', file), hint, h('label', { class: 'field' }, 'Authenticator code', code), status,
      h('button', { class: 'btn primary', onclick: async () => {
        const fl = file.files[0];
        if (!fl) return;
        // Catch the wrong file before uploading (full-image.bin is for USB flashing only)
        const head = new Uint8Array(await fl.slice(0, 1).arrayBuffer());
        if (/full-image|bootloader|partitions|boot_app0/i.test(fl.name)) { status.textContent = fl.name + ' is for USB flashing. Use ' + (target === 'fs' ? 'littlefs.bin' : 'firmware.bin') + ' from the same build.'; return; }
        if (target === 'app' && (head[0] !== 0xE9 || fl.size > 0x1C0000)) { status.textContent = 'Not an ESP32 app image that fits the 1.75 MB slot. Use firmware.bin.'; return; }
        if (target === 'fs' && fl.size !== 0x60000) { status.textContent = 'The web UI image must be exactly 384 KB (littlefs.bin from the same build).'; return; }
        status.textContent = 'Uploading... do not close this page.';
        try {
          const r = await fetch('/api/ota', { method: 'POST', credentials: 'same-origin', headers: { 'X-PF': '1', 'X-TOTP': code.value, 'X-Target': target, 'Content-Type': 'application/octet-stream' }, body: file.files[0] });
          const j = await r.json().catch(() => ({}));
          if (!r.ok) throw new Error(j.error || 'HTTP ' + r.status);
          status.textContent = 'Done. The device is rebooting; this page reloads in 15 s.';
          setTimeout(() => location.reload(), 15000);
        } catch (e) { status.textContent = e.message; }
      } }, 'Upload and reboot'));
  };

  mount(v, 
    h('header', { class: 'col', style: { gap: '6px' } }, h('a', { href: '#/settings', class: 'small' }, '‹ Settings'), h('h1', {}, 'System')),
    h('section', { class: 'card pad col', style: { gap: '12px' } }, h('h2', {}, 'Network'), field('hostname', 'Hostname'), field('ssid', 'Wi-Fi network'),
      field('wifiPass', 'Wi-Fi password (leave empty to keep; spaces are kept exactly)', 'password', Object.assign({ value: '' }, LITERAL)),
      field('ssid2', 'Fallback Wi-Fi (optional)'),
      field('wifiPass2', 'Fallback password (leave empty to keep)', 'password', Object.assign({ value: '' }, LITERAL))),
    (function () {
      const pstate = { mode: s.loginMode || 0 };
      f.pcPassword = h('input', { type: 'password', value: '', autocapitalize: 'none', autocorrect: 'off', spellcheck: 'false', inputmode: 'numeric' });
      const credLabel = h('span', {});
      const modeBox = h('div');
      const note = h('p', { class: 'small muted', style: { margin: 0 } });
      const draw = () => {
        f.pcPassword.maxLength = pstate.mode === 1 ? 6 : 4;
        f.pcPassword.placeholder = pstate.mode === 1 ? 'your 4 or 6 digit panel code' : pstate.mode === 2 ? 'your 4-digit code' : '4 hex digits';
        const labels = { 0: ['PC password (4 hex digits)', 'PC password (set; leave empty to keep)'],
          1: ['User PIN (your keypad code, 4 or 6 digits)', 'User PIN (set; leave empty to keep)'],
          2: ['Code to try (4 digits)', 'Code (set; leave empty to keep)'] };
        credLabel.textContent = labels[pstate.mode][s.credentialSet ? 1 : 0];
        note.textContent = pstate.mode === 1 ? 'Logs in with your keypad user code (ParadoxMqtt32 style). No installer code or PC password needed.'
          : pstate.mode === 2 ? 'Tries PC-password and user-PIN login in turn until one is accepted. Good when you are not sure which your panel wants.'
          : 'Logs in as WinLoad with the panel PC password (section 911).';
        modeBox.replaceChildren(seg([[0, 'PC password'], [1, 'User PIN'], [2, 'Auto']], pstate.mode, (m) => { pstate.mode = m; draw(); }));
      };
      draw();
      f._loginMode = () => pstate.mode;
      return h('section', { class: 'card pad col', style: { gap: '12px' } }, h('h2', {}, 'Panel login'),
        h('div', { class: 'col' }, h('span', { class: 'small muted' }, 'How the ESP signs in to the panel'), modeBox), note,
        h('label', { class: 'field' }, credLabel, f.pcPassword),
        flagRow('syncPanelClock', 'Sync panel clock daily'), flagRow('bridgeAllowed', 'Allow serial bridge when port is released'));
    })(),
    h('section', { class: 'card pad col', style: { gap: '12px' } }, h('h2', {}, 'Time'), field('tz', 'Time zone (POSIX TZ string)'), field('ntp', 'NTP server')),
    h('section', { class: 'card pad col', style: { gap: '12px' } }, h('h2', {}, 'MQTT (push only)'), flagRow('mqttEnabled', 'Publish events and state'),
      field('mqttHost', 'Broker host'), field('mqttPort', 'Port', 'number'), field('mqttUser', 'Username'), field('mqttPass', 'Password (leave empty to keep)', 'password', { value: '' }),
      field('mqttBase', 'Base topic')),
    h('section', { class: 'card pad col', style: { gap: '12px' } }, h('h2', {}, 'Telegram notifications'),
      flagRow('tgEnabled', 'Send Telegram messages'),
      field('tgToken', s.tgTokenSet ? 'Bot token (set; leave empty to keep)' : 'Bot token (from @BotFather)', 'password', Object.assign({ value: '' }, LITERAL)),
      field('tgChat', 'Chat ID (your user or group id)'),
      h('span', { class: 'small muted' }, 'What to send:'),
      triRow('Perimeter zones (doors/windows)', 'perim'),
      triRow('Interior zones (motion)', 'interior'),
      flagRow('tgArm', 'Arm / disarm'),
      flagRow('tgAlarm', 'Alarm / siren'),
      flagRow('tgTrouble', 'Troubles (power, battery, comms)'),
      h('button', { class: 'btn', onclick: async () => {
        const body = { chat: f.tgChat.value };
        if (f.tgToken.value) body.token = f.tgToken.value.trim();
        try { await api('/api/telegram/test', body); toast('Test message sent', 'ok'); } catch (e) { toast(e.message, 'error'); }
      } }, 'Send test message'),
      h('p', { class: 'small muted', style: { margin: 0 } }, 'Create a bot with @BotFather, message it once (or add it to a group), then use its chat id. Save settings to apply the on/off choices.')),
    err, h('button', { class: 'btn primary', style: { marginTop: '12px', width: '100%' }, onclick: saveAll }, 'Save settings'),
    h('section', {}, h('h2', {}, 'Firmware'), h('div', { class: 'grid2' },
      h('button', { class: 'btn', onclick: () => upload('app') }, 'Update firmware'), h('button', { class: 'btn', onclick: () => upload('fs') }, 'Update web UI')),
    h('p', { class: 'small muted', style: { margin: 0 } }, 'Uploads need an authenticator code. Build files are in .pio/build/<env>/.'),
    h('button', { class: 'btn danger', onclick: () => withPin('Reboot the ESP', (pin) => api('/api/system/reboot', { pin })) }, 'Reboot ESP')));
}

// ---------------------------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------------------------
async function viewDiag(v) {
  let d;
  try { d = await api('/api/diag?packets=12'); } catch (e) { return toast(e.message, 'error'); }
  if (route() !== 'diagnostics') return;
  const L = d.link, P = d.panel, E = d.esp;
  const ok = (b) => b ? [C.green, 'OK'] : [C.amber, 'Check'];
  const checks = [
    ['Panel serial', ...(L.state === 'online' ? [C.green, 'OK'] : [C.amber, L.state.replace('_', ' ')])],
    ['Checksums', ...(L.checksumErrors ? [C.amber, L.checksumErrors + ' errors'] : [C.green, 'OK'])],
    ['Wi-Fi', ...(E.rssi ? [wifiColor(wifiLevel(E.rssi)), WIFI_LABEL[wifiLevel(E.rssi)] + ' · ' + E.rssi + ' dBm'] : [C.amber, 'n/a'])],
    ['Time sync', ...ok(E.clock)],
    ['Memory', ...(E.heapMin > 40000 ? [C.green, 'OK'] : [C.amber, 'Low'])],
    ['Web', C.green, (E.https ? 'HTTPS' : 'HTTP') + ' · ' + E.wsClients + ' live'],
  ];
  const pmax = Math.max(1, ...L.perMinute);
  const kv = (k, val, color) => h('div', { class: 'kv' }, h('span', {}, k), h('span', { class: 'mono', style: color ? { color } : null }, val));
  mount(v, 
    h('header', { class: 'col', style: { gap: '6px' } }, h('a', { href: '#/settings', class: 'small' }, '‹ Settings'),
      h('div', { class: 'row between' }, h('h1', {}, 'Diagnostics'), isAdmin() ? h('a', { class: 'btn', href: '#/log', style: { height: '36px', display: 'flex', alignItems: 'center', fontSize: '13px' } }, 'Device log') : null)),
    h('section', {}, h('h2', {}, 'Health'), h('div', { class: 'grid2' }, checks.map(([n, c, s]) => h('div', { class: 'card health' }, h('span', { class: 'small muted' }, n),
      h('span', { class: 'row', style: { gap: '6px', fontWeight: 600, fontSize: '13px', color: c } }, h('span', { class: 'dot', style: { background: c } }), s))))),
    h('section', {}, h('h2', {}, 'Serial link to panel'), h('div', { class: 'card' },
      kv('Session', L.state === 'online' ? 'Logged in · ' + dur(L.sessionSec) : L.state, L.state === 'online' ? C.green : C.amber),
      kv('Line', L.uart), kv('Last packet', L.lastRxMs < 0 ? 'never' : (L.lastRxMs / 1000).toFixed(1) + ' s ago'), kv('Avg response', L.avgResponseMs + ' ms'),
      kv('Packets RX / TX', L.rx.toLocaleString() + ' / ' + L.tx.toLocaleString()), kv('Raw bytes received', L.rxBytes.toLocaleString() + (L.discardedBytes ? ' (' + L.discardedBytes + ' unusable)' : ''), L.discardedBytes ? C.amber : null),
      kv('Checksum errors', String(L.checksumErrors), L.checksumErrors ? C.amber : null),
      kv('Timeouts', String(L.timeouts)), kv('Re-logins', String(L.relogins)), L.lastError ? kv('Last panel error', L.lastError, C.amber) : null),
    h('div', { class: 'card pad col' }, h('div', { class: 'row between small muted' }, h('span', {}, 'Packets per minute · last 30 min'), h('span', { class: 'mono' }, 'peak ' + pmax)),
      h('div', { class: 'bars', style: { height: '56px' }, role: 'img', 'aria-label': 'Packets per minute' }, L.perMinute.map((n) => h('button', { tabindex: '-1', 'aria-hidden': 'true' }, h('span', { style: { height: (n / pmax * 100) + '%' } })))))),
    h('section', {}, h('div', { class: 'row between' }, h('h2', {}, 'Packet monitor'),
      h('button', { class: 'btn', style: { height: '32px', fontSize: '12px' }, onclick: () => { S.diagPaused = !S.diagPaused; render(); } }, S.diagPaused ? 'Resume' : 'Pause')),
    h('div', { class: 'pkts' }, d.packets.map((p) => h('div', { class: 'row', style: { alignItems: 'flex-start', gap: '8px' } },
      h('span', { class: 'muted', style: { flex: 'none' } }, (p.ago / 1000).toFixed(1) + 's'), h('span', { style: { width: '20px', flex: 'none', color: p.dir === 'RX' ? C.green : '#8DB6FF' } }, p.dir),
      h('span', { class: 'col', style: { flex: 1, minWidth: 0, gap: '2px' } }, h('span', {}, p.name), h('span', { class: 'h' }, p.hex)))))),
    h('section', {}, h('h2', {}, 'Panel'), h('div', { class: 'card' }, kv('Model', P.model + (P.label ? ' (' + P.label + ')' : '')), kv('Firmware', P.firmware),
      kv('Serial number', P.serial), kv('Zones enabled', String(P.zonesEnabled)), kv('Names loaded', P.labelsLoaded ? (P.labelsEpoch ? fmtDay(P.labelsEpoch) + ' ' + fmtTime(P.labelsEpoch) : 'yes') : 'no'),
      kv('Panel clock', P.clock), kv('Partition byte base', String(P.partitionBase)))),
    h('section', {}, h('h2', {}, 'ESP32 bridge'), h('div', { class: 'card' }, kv('Firmware', E.fw + ' · built ' + E.built), kv('Uptime', dur(E.uptime) + ' · reset ' + E.reset),
      kv('Free heap / min', Math.round(E.heap / 1024) + ' KB / ' + Math.round(E.heapMin / 1024) + ' KB'), kv('Storage (LittleFS)', Math.round(E.fsUsed / 1024) + ' KB / ' + Math.round(E.fsTotal / 1024) + ' KB'),
      kv('Wi-Fi', h('span', { style: { display: 'inline-flex', alignItems: 'center', gap: '6px' } }, E.ssid + ' · ch ' + E.channel + ' · ', wifiIndicator(E.rssi))), kv('IP / hostname', E.ip + ' · ' + E.hostname), kv('MAC', E.mac),
      kv('Time (NTP)', E.clock ? 'Synced' : 'Not set', E.clock ? C.green : C.amber), kv('Stored events', String(E.events)))),
    h('section', { class: 'grid2' },
      h('button', { class: 'btn', onclick: () => withPin('Reconnect to panel', (pin) => api('/api/panel/reconnect', { pin })) }, 'Reconnect panel'),
      h('button', { class: 'btn', onclick: async () => { await api('/api/panel/reload', {}); toast('Reloading labels', 'ok'); } }, 'Reload labels'),
      h('a', { class: 'btn', href: '/api/diag/summary.txt', download: 'paradox-summary.txt', style: { display: 'flex', alignItems: 'center', justifyContent: 'center' } }, 'Download summary'),
      h('button', { class: 'btn danger', onclick: () => withPin('Reboot the ESP', (pin) => api('/api/system/reboot', { pin })) }, 'Reboot ESP')));
  if (!S.diagPaused) S.diagTimer = setTimeout(() => { if (route() === 'diagnostics' && !sheetOpen()) render(); }, 2000);
}


// ---------------------------------------------------------------------------------------------
// Device log (what the USB serial port prints)
// ---------------------------------------------------------------------------------------------
function logLineText(l, uptimeMs) {
  if (l.ts) return fmtTime(l.ts) + ':' + pad2(new Date(l.ts * 1000).getSeconds());
  return '+' + (l.ms / 1000).toFixed(1) + 's';
}
function logColor(t) {
  if (/^E \(|error|fail|reject|lost|no reply/i.test(t)) return '#FF8A8D';
  if (/^W \(|warn|unusable|without a valid/i.test(t)) return C.amber;
  if (/answered|accepted|online|connected/i.test(t)) return C.green;
  return '#C3C9D2';
}
function viewLog(v) {
  if (!S.log) S.log = { lines: [], last: 0, paused: false, filter: '' };
  const L = S.log;
  const box = h('div', { class: 'pkts', style: { maxHeight: '62vh', overflow: 'auto', fontSize: '12px', gap: '3px' }, role: 'log', 'aria-live': 'off' });
  const filter = h('input', { type: 'text', placeholder: 'Filter (e.g. Panel, Wi-Fi, Web)', value: L.filter, 'aria-label': 'Filter log lines',
    oninput: () => { L.filter = filter.value; draw(); } });
  const pauseBtn = h('button', { class: 'btn', style: { height: '36px', fontSize: '13px' }, onclick: () => { L.paused = !L.paused; pauseBtn.textContent = L.paused ? 'Resume' : 'Pause'; if (!L.paused) poll(); } }, L.paused ? 'Resume' : 'Pause');
  const draw = () => {
    const f = L.filter.toLowerCase();
    const atBottom = box.scrollHeight - box.scrollTop - box.clientHeight < 40;
    box.replaceChildren(...L.lines.filter((l) => !f || l.text.toLowerCase().includes(f)).map((l) =>
      h('div', { class: 'row', style: { alignItems: 'flex-start', gap: '8px' } }, h('span', { class: 'muted', style: { flex: 'none', minWidth: '64px' } }, logLineText(l)),
        h('span', { style: { color: logColor(l.text), wordBreak: 'break-word' } }, l.text))));
    if (!box.childNodes.length) box.append(h('span', { class: 'muted' }, 'No lines yet.'));
    if (atBottom || L.first) { box.scrollTop = box.scrollHeight; L.first = false; }
  };
  const poll = async () => {
    clearTimeout(S.logTimer);
    if (route() !== 'log') return;
    try {
      const r = await api('/api/log?after=' + L.last);
      if (r.last < L.last) { L.lines = []; L.last = 0; return poll(); }  // device rebooted: fetch from the start
      L.lines = L.lines.concat(r.lines).slice(-500);
      L.last = r.last;
      draw();
    } catch (e) { /* keep polling */ }
    if (!L.paused && route() === 'log') S.logTimer = setTimeout(poll, 1500);
  };
  L.first = true;
  mount(v,
    h('header', { class: 'col', style: { gap: '6px' } }, h('a', { href: '#/diagnostics', class: 'small' }, '‹ Diagnostics'), h('h1', {}, 'Device log')),
    h('p', { class: 'small muted', style: { margin: '6px 0 0' } }, 'Live copy of the USB serial output: panel link, Wi-Fi, web and system messages. Last 120 lines are kept on the device.'),
    h('div', { class: 'row', style: { marginTop: '12px', gap: '8px' } }, h('div', { style: { flex: 1 } }, filter), pauseBtn),
    h('section', {}, box),
    h('div', { class: 'grid2', style: { marginTop: '12px' } },
      h('a', { class: 'btn', href: '/api/log.txt', download: 'paradox-device-log.txt', style: { display: 'flex', alignItems: 'center', justifyContent: 'center' } }, 'Download'),
      h('button', { class: 'btn', onclick: async () => { await api('/api/log/clear', {}); L.lines = []; L.last = 0; poll(); } }, 'Clear')));
  draw();
  poll();
}

document.addEventListener('DOMContentLoaded', boot);
