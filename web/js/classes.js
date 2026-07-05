'use strict';

/* ---------------- classes ---------------- */

async function viewClasses(main, editId) {
  const classes = await api('GET', '/api/classes');
  const canEdit = me.is_editor || me.is_admin;

  const listPanel = el('div', { class: 'panel' },
    el('div', { class: 'row', style: 'margin-bottom:14px' },
      el('h2', { class: 'grow' }, 'Document classes'),
      canEdit ? el('button', { class: 'btn', onclick: () => nav('classes', 'new') }, '+ New class') : null),
    classes.length
      ? el('table', {},
          el('thead', {}, el('tr', {},
            el('th', {}, 'Name'), el('th', {}, 'Inherits from'), el('th', {}, 'Documents'),
            el('th', {}, 'Notifications'), canEdit ? el('th', {}, '') : null)),
          el('tbody', {}, classes.map(c => el('tr', {},
            el('td', {},
              el('strong', {}, c.name),
              c.description ? el('div', { class: 'muted' }, c.description) : null),
            el('td', {}, c.parent_name || '—'),
            el('td', {}, String(c.doc_count)),
            el('td', {}, (c.access || canEdit)
              ? el('button', {
                  class: 'btn secondary small',
                  onclick: async (e) => {
                    const r = await api('POST', '/api/subscriptions', { class_id: c.id, on: !c.subscribed });
                    c.subscribed = r.subscribed;
                    e.target.textContent = c.subscribed ? '🔔 Subscribed' : '🔕 Notify me';
                  }
                }, c.subscribed ? '🔔 Subscribed' : '🔕 Notify me')
              : el('span', { class: 'muted' }, 'no access')),
            canEdit ? el('td', {}, el('button', {
              class: 'btn secondary small', onclick: () => nav('classes', c.id)
            }, 'Edit')) : null))))
      : el('p', { class: 'muted' }, 'No document classes defined yet.'));
  main.append(listPanel);

  if (canEdit && editId) main.append(await classEditor(classes, editId === 'new' ? null : editId));
}

async function classEditor(classes, cid) {
  const cls = cid ? await api('GET', '/api/classes/' + cid) : null;
  const users = await api('GET', '/api/users');
  const groups = await api('GET', '/api/groups');

  const name = el('input', { type: 'text', value: cls ? cls.name : '' });
  const desc = el('input', { type: 'text', value: cls ? cls.description : '' });
  const parent = el('select', {},
    el('option', { value: 0 }, '— none —'),
    classes.filter(c => !cid || c.id !== cid).map(c =>
      el('option', { value: c.id, selected: cls && cls.parent_id === c.id }, c.name)));

  /* attributes (own only — inherited shown read-only) */
  const attrRows = el('div', {});
  function addAttrRow(a) {
    const rn = el('input', { type: 'text', value: a ? a.name : '', placeholder: 'Attribute name' });
    const rt = el('select', { style: 'width:140px' }, Object.keys(ATTR_TYPE_LABELS).map(t =>
      el('option', { value: t, selected: a && a.type === t }, ATTR_TYPE_LABELS[t])));
    const rq = el('input', { type: 'checkbox', checked: a ? a.required : false });
    const rmin = el('input', { type: 'number', placeholder: 'min', style: 'width:80px',
      value: a && a.min !== null && a.min !== undefined ? a.min : '' });
    const rmax = el('input', { type: 'number', placeholder: 'max', style: 'width:80px',
      value: a && a.max !== null && a.max !== undefined ? a.max : '' });
    const renum = el('input', { type: 'text', placeholder: 'Allowed values, comma-separated', style: 'width:240px',
      value: a && a.enum_values ? a.enum_values.join(', ') : '' });
    function updateVisibility() {
      const numeric = rt.value === 'int' || rt.value === 'uint' || rt.value === 'float';
      rmin.style.display = numeric ? '' : 'none';
      rmax.style.display = numeric ? '' : 'none';
      renum.style.display = rt.value === 'enum' ? '' : 'none';
    }
    rt.addEventListener('change', updateVisibility);
    updateVisibility();
    const row = el('div', { class: 'attr-row' },
      rn, rt, rmin, rmax, renum, el('label', { class: 'chk' }, rq, 'required'),
      el('button', { class: 'pill gray', style: 'border:none;cursor:pointer', onclick: () => row.remove() }, '✕'));
    row._get = () => rn.value.trim() ? {
      name: rn.value.trim(), type: rt.value, required: rq.checked,
      min: rmin.value !== '' ? +rmin.value : null,
      max: rmax.value !== '' ? +rmax.value : null,
      enum_values: renum.value.split(',').map(s => s.trim()).filter(Boolean)
    } : null;
    attrRows.append(row);
  }
  (cls ? cls.attrs.filter(a => !a.inherited) : []).forEach(addAttrRow);

  /* permissions */
  let perms = cls ? cls.perms.slice() : [];
  const permChips = el('div', {});
  const userSel = el('select', { style: 'width:200px' },
    el('option', { value: 0 }, 'Allow user…'),
    users.map(u => el('option', { value: u.id }, u.username)));
  const groupSel = el('select', { style: 'width:200px' },
    el('option', { value: 0 }, 'Allow group…'),
    groups.map(g => el('option', { value: g.id }, g.name)));
  function renderPerms() {
    setChildren(permChips,
      perms.length ? null : el('span', { class: 'muted' }, 'No one is allowed yet (only administrators will see documents of this class).'),
      perms.map((p, i) => el('span', { class: 'pill' },
        p.user_id ? '👤 ' + p.user_name : '👥 ' + p.group_name,
        el('button', { onclick: () => { perms.splice(i, 1); renderPerms(); } }, '✕'))));
  }
  renderPerms();
  userSel.addEventListener('change', () => {
    const u = users.find(x => x.id === +userSel.value);
    if (u && !perms.some(p => p.user_id === u.id)) perms.push({ user_id: u.id, user_name: u.username });
    userSel.value = 0; renderPerms();
  });
  groupSel.addEventListener('change', () => {
    const g = groups.find(x => x.id === +groupSel.value);
    if (g && !perms.some(p => p.group_id === g.id)) perms.push({ group_id: g.id, group_name: g.name });
    groupSel.value = 0; renderPerms();
  });

  /* default folders: file new documents into a folder, per group or per user */
  const folderRows = el('div', {});
  function addFolderRow(existing) {
    const typeSel = el('select', { style: 'width:80px' },
      el('option', { value: 'group', selected: !existing || !!existing.group_id }, 'Group'),
      el('option', { value: 'user', selected: existing && !!existing.user_id }, 'User'));
    const gSel = el('select', { style: 'width:180px' },
      el('option', { value: 0 }, '— group —'),
      groups.map(g => el('option', { value: g.id, selected: existing && existing.group_id === g.id }, g.name)));
    const uSel = el('select', { style: 'width:180px;display:none' },
      el('option', { value: 0 }, '— user —'),
      users.map(u => el('option', { value: u.id, selected: existing && existing.user_id === u.id }, u.username)));
    const fSel = el('select', { style: 'width:240px' }, el('option', { value: 0 }, '— folder —'));
    function target() { return typeSel.value === 'group' ? gSel : uSel; }
    async function loadFolders() {
      const id = +target().value;
      setChildren(fSel, el('option', { value: 0 }, '— folder —'));
      if (!id) return;
      try {
        const path = typeSel.value === 'group' ? '/api/groups/' + id + '/folders' : '/api/users/' + id + '/folders';
        const tree = await api('GET', path);
        const match = existing && (typeSel.value === 'group' ? existing.group_id === id : existing.user_id === id);
        fSel.append(...folderOptions(tree.folders, match ? existing.folder_id : 0));
      } catch { /* no access */ }
    }
    function updateVisibility() {
      gSel.style.display = typeSel.value === 'group' ? '' : 'none';
      uSel.style.display = typeSel.value === 'user' ? '' : 'none';
      loadFolders();
    }
    typeSel.addEventListener('change', updateVisibility);
    gSel.addEventListener('change', loadFolders);
    uSel.addEventListener('change', loadFolders);
    updateVisibility();
    const row = el('div', { class: 'row', style: 'margin-bottom:8px' },
      typeSel, gSel, uSel, fSel,
      el('button', { class: 'mini', onclick: () => row.remove() }, '✕'));
    row._get = () => {
      const fid = +fSel.value;
      if (!fid) return null;
      return typeSel.value === 'group'
        ? (+gSel.value ? { group_id: +gSel.value, folder_id: fid } : null)
        : (+uSel.value ? { user_id: +uSel.value, folder_id: fid } : null);
    };
    folderRows.append(row);
  }
  (cls ? cls.folders.filter(f => !f.inherited) : []).forEach(addFolderRow);
  const inheritedFolders = cls ? cls.folders.filter(f => f.inherited) : [];

  const inherited = cls ? cls.attrs.filter(a => a.inherited) : [];

  /* attribute violations: documents whose stored values no longer satisfy
   * this class's current type/range/enum constraints */
  const violationsBox = el('div', {}, el('p', { class: 'muted' }, 'Loading…'));
  if (cid) {
    api('GET', '/api/classes/' + cid + '/violations').then(vs => {
      setChildren(violationsBox, vs.length
        ? el('table', {},
            el('thead', {}, el('tr', {},
              el('th', {}, 'Document'), el('th', {}, 'Attribute'), el('th', {}, 'Value'), el('th', {}, 'Problem'))),
            el('tbody', {}, vs.map(v => el('tr', {},
              el('td', {}, el('a', {
                href: '#', onclick: (e) => { e.preventDefault(); nav('doc', v.document_id); }
              }, v.document_title)),
              el('td', {}, v.attr_name),
              el('td', {}, v.value || el('em', {}, 'empty')),
              el('td', { class: 'muted' }, v.reason)))))
        : el('p', { class: 'muted' }, 'No documents currently violate this class’s attribute constraints.'));
    }).catch(e => showErr(violationsBox, e));
  }

  const panel = el('div', { class: 'panel' },
    el('h2', {}, cid ? 'Edit class "' + cls.name + '"' : 'New document class'),
    el('div', { class: 'row top' },
      el('label', { class: 'fld grow' }, el('span', {}, 'Name *'), name),
      el('label', { class: 'fld grow' }, el('span', {}, 'Inherits from'), parent)),
    el('label', { class: 'fld' }, el('span', {}, 'Description'), desc),
    el('h3', {}, 'Attributes'),
    inherited.length
      ? el('p', { class: 'muted', style: 'margin-bottom:8px' },
          'Inherited: ' + inherited.map(a => a.name + ' (' + a.from_class + ')').join(', '))
      : null,
    attrRows,
    el('button', { class: 'btn secondary small', onclick: () => addAttrRow() }, '+ Add attribute'),
    el('h3', {}, 'Workflows'),
    el('p', { class: 'muted', style: 'margin-bottom:8px' },
      cls && cls.workflows.length
        ? 'Applicable to this class: ' + cls.workflows.map(w => w.name).join(', ') + '. '
        : 'No workflows apply to this class yet. ',
      'Workflows are separate entities — define them under the ',
      el('a', { href: '#', onclick: (e) => { e.preventDefault(); nav('workflows'); } }, 'Workflows'),
      ' tab and bind them to a class with a class "…" statement.'),
    el('h3', {}, 'Allowed users & groups'),
    permChips,
    el('div', { class: 'row mt' }, userSel, groupSel),
    el('h3', {}, 'Default folders'),
    el('p', { class: 'muted', style: 'margin-bottom:8px' },
      'New documents of this class are automatically filed into the chosen folder of each group or user target ',
      '(e.g. an invoice can land in finance’s "Invoices" and in a different warehouse folder at the same time, ',
      'or in a specific user’s private folder). Subclasses inherit these defaults.'),
    inheritedFolders.length
      ? el('p', { class: 'muted', style: 'margin-bottom:8px' },
          'Inherited: ' + inheritedFolders.map(f =>
            (f.group_id ? f.group_name : 'user ' + f.user_name) + ' / ' + f.folder_name +
            ' (from ' + f.from_class + ')').join(', '))
      : null,
    folderRows,
    el('button', { class: 'btn secondary small', onclick: () => addFolderRow() }, '+ Add default folder'),
    cid ? el('h3', {}, 'Attribute violations') : null,
    cid ? violationsBox : null,
    el('div', { class: 'row mt' },
      el('button', { class: 'btn', onclick: save }, cid ? 'Save class' : 'Create class'),
      el('button', { class: 'btn secondary', onclick: () => nav('classes') }, 'Close'),
      cid && !cls.doc_count ? el('button', {
        class: 'btn danger', style: 'margin-left:auto',
        onclick: async () => {
          if (!confirm('Delete this class?')) return;
          try { await api('DELETE', '/api/classes/' + cid); nav('classes'); }
          catch (e) { showErr(panel, e); }
        }
      }, 'Delete class') : null));

  async function save() {
    try {
      const body = {
        name: name.value.trim(),
        parent_id: +parent.value || null,
        description: desc.value.trim(),
        attrs: [...attrRows.children].map(r => r._get()).filter(Boolean),
        perms: perms.map(p => p.user_id ? { user_id: p.user_id } : { group_id: p.group_id }),
        folders: [...folderRows.children].map(r => r._get()).filter(Boolean)
      };
      const r = cid
        ? await api('PUT', '/api/classes/' + cid, body)
        : await api('POST', '/api/classes', body);
      nav('classes', r.id);
    } catch (e) { showErr(panel, e); }
  }

  return panel;
}
