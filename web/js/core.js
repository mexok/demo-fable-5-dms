'use strict';

/* ---------------- state & api ---------------- */

let token = localStorage.getItem('dms_token') || null;
let me = null;
let view = { name: 'documents' };
let unread = 0;

async function api(method, path, body) {
  const opts = { method, headers: {} };
  if (token) opts.headers['Authorization'] = 'Bearer ' + token;
  if (body !== undefined) {
    opts.headers['Content-Type'] = 'application/json';
    opts.body = JSON.stringify(body);
  }
  const res = await fetch(path, opts);
  if (res.status === 401 && me) { logout(false); throw new Error('session expired'); }
  const data = await res.json().catch(() => ({}));
  if (!res.ok) throw new Error(data.error || ('request failed (' + res.status + ')'));
  return data;
}

function logout(callServer = true) {
  if (callServer) api('POST', '/api/logout').catch(() => {});
  token = null; me = null;
  shortcutOverrides = {};
  localStorage.removeItem('dms_token');
  render();
}

/* ---------------- tiny DOM helper ---------------- */

function el(tag, attrs, ...children) {
  const n = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs || {})) {
    if (k === 'class') n.className = v;
    else if (k.startsWith('on')) n.addEventListener(k.slice(2), v);
    else if (k === 'checked') n.checked = !!v;
    else if (k === 'value') n.value = v;
    else if (k === 'disabled') n.disabled = !!v;
    else if (k === 'selected') n.selected = !!v;
    else n.setAttribute(k, v);
  }
  for (const c of children.flat(Infinity)) {
    if (c === null || c === undefined || c === false) continue;
    n.append(c.nodeType ? c : document.createTextNode(c));
  }
  return n;
}
const app = () => document.getElementById('app');

/* replaceChildren that flattens arrays and skips null/undefined/false */
function setChildren(n, ...kids) {
  n.replaceChildren();
  for (const c of kids.flat(Infinity)) {
    if (c === null || c === undefined || c === false) continue;
    n.append(c.nodeType ? c : document.createTextNode(c));
  }
}

function errBox(msg) { return el('div', { class: 'error-msg' }, msg); }

function showErr(container, e) {
  container.querySelectorAll('.error-msg').forEach(x => x.remove());
  container.prepend(errBox(e.message || String(e)));
}

function fmtSize(n) {
  if (n > 1048576) return (n / 1048576).toFixed(1) + ' MB';
  if (n > 1024) return (n / 1024).toFixed(1) + ' KB';
  return n + ' B';
}

function fileToB64(file) {
  return new Promise((resolve, reject) => {
    const r = new FileReader();
    r.onload = () => resolve(String(r.result).split(',')[1] || '');
    r.onerror = reject;
    r.readAsDataURL(file);
  });
}

/* build the right input control for an attribute definition
 * (text / date / int / uint / float / enum), prefilled with `value` */
function attrInput(a, value) {
  if (a.type === 'enum') {
    return el('select', {},
      el('option', { value: '' }, '—'),
      (a.enum_values || []).map(v => el('option', { value: v, selected: value === v }, v)));
  }
  const attrs = { value: value || '' };
  if (a.type === 'date') attrs.type = 'date';
  else if (a.type === 'int' || a.type === 'uint' || a.type === 'float') {
    attrs.type = 'number';
    if (a.type === 'float') attrs.step = 'any';
    if (a.min !== null && a.min !== undefined) attrs.min = a.min;
    else if (a.type === 'uint') attrs.min = 0;
    if (a.max !== null && a.max !== undefined) attrs.max = a.max;
  } else attrs.type = 'text';
  return el('input', attrs);
}

const ATTR_TYPE_LABELS = {
  text: 'text', date: 'date', int: 'integer', uint: 'unsigned integer',
  float: 'floating-point', enum: 'enum'
};

/* ---------------- shell ---------------- */

function nav(name, arg) { view = { name, arg }; render(); }

async function render() {
  if (!me) { renderLogin(); return; }
  const tabs = [
    ['documents', 'Documents'],
    ['folders', 'Folders'],
    ['classes', 'Classes'],
    ['workflows', 'Workflows'],
  ];
  if (me.is_admin) tabs.push(['admin', 'Administration']);

  const header = el('header', {},
    el('div', { class: 'brand' }, 'D', el('span', {}, 'MS')),
    tabs.map(([id, label]) =>
      el('button', {
        class: 'tab' + (view.name === id || (id === 'documents' && view.name === 'doc') ? ' active' : ''),
        onclick: () => nav(id)
      }, label)),
    el('button', {
      class: 'tab' + (view.name === 'notifications' ? ' active' : ''),
      onclick: () => nav('notifications')
    }, 'Notifications', unread ? el('span', { class: 'badge' }, String(unread)) : null),
    el('div', { class: 'spacer' }),
    el('button', {
      class: 'btn secondary small', title: 'Documentation (g h)',
      onclick: () => toggleDocs()
    }, view.name === 'docs' ? '← Back' : '📖 Docs'),
    el('button', {
      class: 'btn secondary small', title: 'Keyboard shortcuts (?)',
      onclick: () => openShortcutsDialog()
    }, '⌨'),
    el('span', { class: 'who' },
      me.username + (me.is_admin ? ' · admin' : me.is_editor ? ' · editor' : '')),
    el('button', { class: 'btn secondary small', onclick: () => logout() }, 'Sign out'));

  const main = el('main', {});
  app().replaceChildren(header, main);

  const hb = helpBox(view.name);
  if (hb) main.append(hb);

  triggerNewDocument = null;
  focusSearchInput = null;

  try {
    if (view.name === 'documents') await viewDocuments(main);
    else if (view.name === 'doc') await viewDocument(main, view.arg);
    else if (view.name === 'folders') await viewFolders(main, view.arg);
    else if (view.name === 'classes') await viewClasses(main, view.arg);
    else if (view.name === 'workflows') await viewWorkflows(main, view.arg);
    else if (view.name === 'admin') await viewAdmin(main);
    else if (view.name === 'notifications') await viewNotifications(main);
    else if (view.name === 'docs') await viewDocs(main, view.arg);
  } catch (e) {
    main.prepend(errBox(e.message || String(e)));
  }
}
