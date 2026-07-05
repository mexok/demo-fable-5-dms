'use strict';

/* ---------------- keyboard shortcuts ---------------- */
/* Two modes: "normal" (shortcuts active) and "insert" (a form field has
 * focus; only Escape does anything, blurring the field back to normal
 * mode). Every action has a default key sequence (single key, or a 'g'
 * prefixed two-key sequence, e.g. "g d"); users can override any of them
 * from the shortcuts dialog, persisted server-side per account. */

let shortcutOverrides = {};   // action id -> combo string, loaded from the server
let uiMode = 'normal';
let keyBuf = [];
let keyBufTimer = null;
let triggerNewDocument = null; // set by viewDocuments while it's the active view
let focusSearchInput = null;   // set by viewDocuments while it's the active view

const SHORTCUT_ACTIONS = [
  { id: 'nav.documents', combo: 'g d', label: 'Go to Documents', run: () => nav('documents') },
  { id: 'nav.folders', combo: 'g f', label: 'Go to Folders', run: () => nav('folders') },
  { id: 'nav.classes', combo: 'g c', label: 'Go to Classes', run: () => nav('classes') },
  { id: 'nav.workflows', combo: 'g w', label: 'Go to Workflows', run: () => nav('workflows') },
  { id: 'nav.admin', combo: 'g a', label: 'Go to Administration', run: () => nav('admin'),
    when: () => me && me.is_admin },
  { id: 'nav.notifications', combo: 'g n', label: 'Go to Notifications', run: () => nav('notifications') },
  { id: 'nav.docs', combo: 'g h', label: 'Toggle the documentation', run: () => toggleDocs() },
  { id: 'new.document', combo: 'n', label: 'New document (Documents tab)',
    run: () => triggerNewDocument && triggerNewDocument() },
  { id: 'search.focus', combo: '/', label: 'Focus the search box (Documents tab)',
    run: () => focusSearchInput && focusSearchInput() },
  { id: 'shortcuts.help', combo: '?', label: 'Show / edit keyboard shortcuts', run: () => openShortcutsDialog() },
];

function effectiveCombo(action) {
  const o = shortcutOverrides[action.id];
  return (o === undefined || o === null) ? action.combo : o;
}

function updateUiMode() {
  const ae = document.activeElement;
  const editable = !!ae && (ae.tagName === 'INPUT' || ae.tagName === 'TEXTAREA' ||
    ae.tagName === 'SELECT' || ae.isContentEditable);
  uiMode = editable ? 'insert' : 'normal';
}

function escapeAction() {
  const dlg = document.querySelector('dialog[open]');
  if (dlg) { dlg.close(); return; }
  if (document.activeElement && document.activeElement.blur) document.activeElement.blur();
  updateUiMode();
}

document.addEventListener('focusin', updateUiMode);
document.addEventListener('focusout', () => setTimeout(updateUiMode, 0));

document.addEventListener('keydown', (e) => {
  updateUiMode();
  if (e.key === 'Escape') { escapeAction(); keyBuf = []; return; }
  if (uiMode === 'insert' || e.ctrlKey || e.metaKey || e.altKey) return;
  keyBuf.push(e.key);
  if (keyBuf.length > 2) keyBuf.shift();
  clearTimeout(keyBufTimer);
  keyBufTimer = setTimeout(() => { keyBuf = []; }, 900);
  const seq1 = keyBuf.slice(-1).join(' ');
  const seq2 = keyBuf.slice(-2).join(' ');
  for (const a of SHORTCUT_ACTIONS) {
    if (a.when && !a.when()) continue;
    const combo = effectiveCombo(a);
    if (!combo) continue;
    if (combo === seq2 || (combo.indexOf(' ') === -1 && combo === seq1)) {
      e.preventDefault();
      a.run();
      keyBuf = [];
      return;
    }
  }
});

async function loadShortcutOverrides() {
  try { shortcutOverrides = (await api('GET', '/api/me/shortcuts')).shortcuts || {}; }
  catch { shortcutOverrides = {}; }
}

function openShortcutsDialog() {
  const dlg = el('dialog', {});
  const rows = SHORTCUT_ACTIONS.filter(a => !a.when || a.when()).map(a => {
    const input = el('input', { type: 'text', readonly: true, style: 'width:110px;text-align:center',
      value: effectiveCombo(a) });
    input.addEventListener('keydown', (e) => {
      e.preventDefault();
      e.stopPropagation();
      if (e.key === 'Escape') { input.blur(); return; }
      if (e.key === 'Backspace' || e.key === 'Delete') { input.value = ''; return; }
      if (['Shift', 'Control', 'Alt', 'Meta'].includes(e.key)) return;
      input.value = e.key === ' ' ? 'Space' : e.key;
    });
    const reset = el('button', {
      class: 'mini', title: 'Reset to default', onclick: () => { input.value = a.combo; }
    }, '↺');
    return { id: a.id, input, row: el('div', { class: 'row', style: 'margin-bottom:6px' },
      el('span', { class: 'grow' }, a.label), input, reset) };
  });
  dlg.append(
    el('h2', {}, 'Keyboard shortcuts'),
    el('p', { class: 'muted', style: 'margin-bottom:12px' },
      'Shortcuts only work in normal mode (i.e. while no form field has focus — press Escape to leave a field). ',
      'Click a box and press a key to rebind it; ↺ restores the default. Navigation shortcuts start with "g".'),
    ...rows.map(r => r.row),
    el('div', { class: 'row mt' },
      el('button', {
        class: 'btn', onclick: async () => {
          const overrides = {};
          for (const r of rows) {
            const a = SHORTCUT_ACTIONS.find(x => x.id === r.id);
            if (r.input.value && r.input.value !== a.combo) overrides[r.id] = r.input.value;
          }
          try {
            await api('PUT', '/api/me/shortcuts', { shortcuts: overrides });
            shortcutOverrides = overrides;
            dlg.close();
          } catch (e) { showErr(dlg, e); }
        }
      }, 'Save'),
      el('button', { class: 'btn secondary', onclick: () => dlg.close() }, 'Cancel')));
  document.body.append(dlg);
  dlg.addEventListener('close', () => dlg.remove());
  dlg.showModal();
}
