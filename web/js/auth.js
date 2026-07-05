'use strict';

/* ---------------- login ---------------- */

function renderLogin() {
  const user = el('input', { type: 'text', placeholder: 'Username', autocomplete: 'username' });
  const pass = el('input', { type: 'password', placeholder: 'Password', autocomplete: 'current-password' });
  const box = el('div', { class: 'panel login-box' },
    el('h1', {}, 'D', el('span', {}, 'MS'), ' Sign in'),
    el('label', { class: 'fld' }, user),
    el('label', { class: 'fld' }, pass),
    el('button', { class: 'btn', style: 'width:100%', onclick: submit }, 'Sign in'));
  async function submit() {
    try {
      const r = await api('POST', '/api/login', { username: user.value.trim(), password: pass.value });
      token = r.token; me = r.user;
      localStorage.setItem('dms_token', token);
      pollNotifs();
      loadShortcutOverrides();
      nav('documents');
    } catch (e) { showErr(box, e); }
  }
  pass.addEventListener('keydown', e => { if (e.key === 'Enter') submit(); });
  user.addEventListener('keydown', e => { if (e.key === 'Enter') pass.focus(); });
  app().replaceChildren(el('div', { class: 'login-wrap' }, box));
  user.focus();
}
