'use strict';

/* ---------------- administration ---------------- */

async function viewAdmin(main) {
  const users = await api('GET', '/api/users');
  const groups = await api('GET', '/api/groups');

  /* --- groups --- */
  const gname = el('input', { type: 'text', placeholder: 'New group name', style: 'width:220px' });
  const groupPanel = el('div', { class: 'panel' },
    el('h2', {}, 'Groups'),
    groups.length
      ? el('table', {},
          el('thead', {}, el('tr', {}, el('th', {}, 'Name'), el('th', {}, 'Members'), el('th', {}, ''))),
          el('tbody', {}, groups.map(g => el('tr', {},
            el('td', {}, g.name),
            el('td', {}, String(g.member_count)),
            el('td', {}, el('button', {
              class: 'btn danger small',
              onclick: async () => {
                if (!confirm('Delete group "' + g.name + '"?')) return;
                await api('DELETE', '/api/groups/' + g.id);
                nav('admin');
              }
            }, 'Delete'))))))
      : el('p', { class: 'muted' }, 'No groups yet. Groups gate workflow steps and class access.'),
    el('div', { class: 'row mt' },
      gname,
      el('button', {
        class: 'btn', onclick: async () => {
          try { await api('POST', '/api/groups', { name: gname.value.trim() }); nav('admin'); }
          catch (e) { showErr(groupPanel, e); }
        }
      }, 'Create group')));

  /* --- users --- */
  const userPanel = el('div', { class: 'panel' },
    el('h2', {}, 'Users'),
    el('table', {},
      el('thead', {}, el('tr', {},
        el('th', {}, 'Username'), el('th', {}, 'Roles'), el('th', {}, 'Groups'), el('th', {}, ''))),
      el('tbody', {}, users.map(u => el('tr', {},
        el('td', {}, el('strong', {}, u.username)),
        el('td', {},
          u.is_admin ? el('span', { class: 'pill' }, 'admin') : null,
          u.is_editor ? el('span', { class: 'pill green' }, 'editor') : null,
          !u.is_admin && !u.is_editor ? el('span', { class: 'pill gray' }, 'user') : null),
        el('td', {}, u.groups.length
          ? u.groups.map(g => el('span', { class: 'pill gray' },
              g.name + (g.access === 'read' ? ' (read)' : '')))
          : el('span', { class: 'muted' }, '—'),
          (u.filter_editor_group_ids || []).length
            ? el('div', { class: 'muted' }, 'filter editor: ' +
                u.filter_editor_group_ids
                  .map(id => (groups.find(g => g.id === id) || {}).name)
                  .filter(Boolean).join(', '))
            : null),
        el('td', {}, el('div', { class: 'row' },
          el('button', { class: 'btn secondary small', onclick: () => userDialog(u, groups) }, 'Edit'),
          u.id !== me.id ? el('button', {
            class: 'btn danger small',
            onclick: async () => {
              if (!confirm('Delete user "' + u.username + '"?')) return;
              await api('DELETE', '/api/users/' + u.id);
              nav('admin');
            }
          }, 'Delete') : null)))))),
    el('div', { class: 'mt' },
      el('button', { class: 'btn', onclick: () => userDialog(null, groups) }, '+ New user')));

  main.append(userPanel, groupPanel);
}

function userDialog(u, groups) {
  const dlg = el('dialog', {});
  const uname = el('input', { type: 'text', value: u ? u.username : '', disabled: !!u });
  const pass = el('input', { type: 'password', placeholder: u ? 'leave empty to keep current' : '' });
  const isAdmin = el('input', { type: 'checkbox', checked: u ? u.is_admin : false });
  const isEditor = el('input', { type: 'checkbox', checked: u ? u.is_editor : false });
  const gchecks = groups.map(g => {
    const mem = u ? u.groups.find(x => x.id === g.id) : null;
    const c = el('input', { type: 'checkbox', checked: !!mem });
    const acc = el('select', { style: 'width:auto', disabled: !mem },
      el('option', { value: 'write', selected: !mem || mem.access !== 'read' }, 'read + write'),
      el('option', { value: 'read', selected: mem && mem.access === 'read' }, 'read only'));
    c.addEventListener('change', () => { acc.disabled = !c.checked; });
    const fe = el('input', {
      type: 'checkbox',
      checked: u ? (u.filter_editor_group_ids || []).includes(g.id) : false
    });
    return {
      id: g.id, box: c, acc, fe,
      row: el('div', { class: 'row', style: 'margin-bottom:6px' },
        el('label', { class: 'chk', style: 'width:180px' }, c, g.name),
        acc,
        el('label', { class: 'chk', title: 'May edit the filters assigned to this group (independent of membership)' },
          fe, 'filter editor'))
    };
  });

  dlg.append(
    el('h2', {}, u ? 'Edit user "' + u.username + '"' : 'New user'),
    el('label', { class: 'fld' }, el('span', {}, 'Username'), uname),
    el('label', { class: 'fld' }, el('span', {}, u ? 'New password' : 'Password *'), pass),
    el('div', { class: 'fld' },
      el('span', { class: 'muted' }, 'Roles'), el('br', {}),
      el('label', { class: 'chk' }, isAdmin, 'administrator (can do everything)'),
      el('label', { class: 'chk' }, isEditor, 'editor (defines document classes)')),
    el('div', { class: 'fld' },
      el('span', { class: 'muted' }, 'Groups — membership grants read or write access to the group\'s folder hierarchy; "filter editor" is the separate right to edit the group\'s saved filters'),
      el('div', { class: 'mt' },
        gchecks.length ? gchecks.map(g => g.row) : el('span', { class: 'muted' }, 'no groups defined'))),
    el('div', { class: 'row mt' },
      el('button', { class: 'btn', onclick: submit }, u ? 'Save' : 'Create'),
      el('button', { class: 'btn secondary', onclick: () => dlg.close() }, 'Cancel')));

  async function submit() {
    try {
      const body = {
        username: uname.value.trim(),
        password: pass.value,
        is_admin: isAdmin.checked,
        is_editor: isEditor.checked,
        group_ids: gchecks.filter(g => g.box.checked).map(g => ({ id: g.id, access: g.acc.value })),
        filter_editor_group_ids: gchecks.filter(g => g.fe.checked).map(g => g.id)
      };
      if (u) await api('PUT', '/api/users/' + u.id, body);
      else await api('POST', '/api/users', body);
      dlg.close();
      nav('admin');
    } catch (e) { showErr(dlg, e); }
  }

  document.body.append(dlg);
  dlg.addEventListener('close', () => dlg.remove());
  dlg.showModal();
}
