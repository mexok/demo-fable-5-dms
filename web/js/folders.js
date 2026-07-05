'use strict';

/* ---------------- per-group document folders ---------------- */

async function viewFolders(main, arg) {
  const groups = me.is_admin ? await api('GET', '/api/groups') : (me.groups || []);
  const scopes = [{ scope: 'user', id: me.id, label: '👤 My folders (private)' },
    ...groups.map(g => ({ scope: 'group', id: g.id, label: g.name }))];
  const cur = (arg && arg.scope && scopes.some(s => s.scope === arg.scope && s.id === arg.id))
    ? arg : scopes[0];
  const tree = cur.scope === 'user'
    ? await api('GET', '/api/users/' + cur.id + '/folders')
    : await api('GET', '/api/groups/' + cur.id + '/folders');
  const canWrite = tree.access === 'write';

  const sSel = el('select', {
    style: 'width:240px',
    onchange: () => { const [scope, id] = sSel.value.split(':'); nav('folders', { scope, id: +id }); }
  }, scopes.map(s => el('option', {
    value: s.scope + ':' + s.id, selected: s.scope === cur.scope && s.id === cur.id
  }, s.label)));

  const byParent = {};
  for (const f of tree.folders) (byParent[f.parent_id || 0] ||= []).push(f);
  const docsByFolder = {};
  for (const d of (tree.documents || [])) (docsByFolder[d.folder_id] ||= []).push(d);

  const panel = el('div', { class: 'panel' });

  function scopeBody() { return cur.scope === 'user' ? { user_id: cur.id } : { group_id: cur.id }; }

  async function moveDoc(docId, folderId) {
    try {
      await api('PUT', '/api/documents/' + docId + '/folder', { ...scopeBody(), folder_id: folderId });
      nav('folders', cur);
    } catch (e) { showErr(panel, e); }
  }
  async function moveFolder(fid, parentId) {
    try {
      await api('PUT', '/api/folders/' + fid, { parent_id: parentId });
      nav('folders', cur);
    } catch (e) { showErr(panel, e); }
  }
  function handleDrop(e, folderId) {
    e.preventDefault();
    e.stopPropagation();
    const doc = e.dataTransfer.getData('text/dms-doc');
    const fol = e.dataTransfer.getData('text/dms-folder');
    if (doc) moveDoc(+doc, folderId);
    else if (fol && +fol !== folderId) moveFolder(+fol, folderId);
  }

  async function newFolder(parentId) {
    const n = prompt('Folder name');
    if (!n || !n.trim()) return;
    try {
      const path = cur.scope === 'user' ? '/api/users/' + cur.id + '/folders' : '/api/groups/' + cur.id + '/folders';
      await api('POST', path, { name: n.trim(), parent_id: parentId });
      nav('folders', cur);
    } catch (e) { showErr(panel, e); }
  }

  function docRow(d, depth) {
    return el('div', {
      class: 'tree-row doc',
      style: 'padding-left:' + (12 + depth * 22) + 'px',
      draggable: canWrite ? 'true' : 'false',
      ondragstart: (e) => e.dataTransfer.setData('text/dms-doc', String(d.id))
    },
      el('span', { class: 'filter-icon' }, '📄'),
      el('a', { href: '#', class: 'grow', onclick: (e) => { e.preventDefault(); nav('doc', d.id); } },
        d.title),
      el('span', { class: 'pill gray' }, d.class_name),
      el('span', { class: 'muted' }, d.created_at));
  }

  function folderRow(f, depth) {
    const row = el('div', {
      class: 'tree-row folder',
      style: 'padding-left:' + (12 + depth * 22) + 'px',
      draggable: canWrite ? 'true' : 'false',
      ondragstart: (e) => e.dataTransfer.setData('text/dms-folder', String(f.id)),
      ondragover: (e) => { if (canWrite) { e.preventDefault(); row.classList.add('drop'); } },
      ondragleave: () => row.classList.remove('drop'),
      ondrop: (e) => { row.classList.remove('drop'); if (canWrite) handleDrop(e, f.id); }
    },
      el('span', { class: 'filter-icon' }, '📁'),
      el('strong', { class: 'grow' }, f.name),
      canWrite ? el('button', { class: 'mini', title: 'New subfolder', onclick: () => newFolder(f.id) }, '+📁') : null,
      canWrite ? el('button', {
        class: 'mini', title: 'Rename', onclick: async () => {
          const n = prompt('New name', f.name);
          if (!n || !n.trim()) return;
          try { await api('PUT', '/api/folders/' + f.id, { name: n.trim() }); nav('folders', cur); }
          catch (e) { showErr(panel, e); }
        }
      }, '✎') : null,
      canWrite ? el('button', {
        class: 'mini', title: 'Delete (contents move to the parent folder)', onclick: async () => {
          if (!confirm('Delete folder "' + f.name + '"? Its contents move up one level.')) return;
          try { await api('DELETE', '/api/folders/' + f.id); nav('folders', cur); }
          catch (e) { showErr(panel, e); }
        }
      }, '✕') : null);
    return [row,
      (docsByFolder[f.id] || []).map(d => docRow(d, depth + 1)),
      (byParent[f.id] || []).map(k => folderRow(k, depth + 1))];
  }

  const rootDrop = el('div', {
    class: 'tree-root-drop' + (canWrite ? '' : ' hidden'),
    ondragover: (e) => { e.preventDefault(); rootDrop.classList.add('drop'); },
    ondragleave: () => rootDrop.classList.remove('drop'),
    ondrop: (e) => { rootDrop.classList.remove('drop'); handleDrop(e, 0); }
  }, 'Drop here to move to the top level / unfile a document');

  setChildren(panel,
    el('div', { class: 'row', style: 'margin-bottom:14px' },
      el('h2', { class: 'grow' }, 'Folders'),
      sSel,
      canWrite ? el('button', { class: 'btn', onclick: () => newFolder(0) }, '+ New folder') : null),
    el('p', { class: 'muted', style: 'margin-bottom:10px' },
      cur.scope === 'user'
        ? 'Your private folder hierarchy — like a group hierarchy, but visible only to you (and administrators). '
        : 'Each group has its own folder hierarchy. ',
      'Your access: ',
      el('span', { class: 'pill ' + (canWrite ? 'green' : 'gray') }, tree.access),
      canWrite ? ' — drag & drop folders and documents to reorganize.'
               : ' — you can browse, but not modify this hierarchy.'),
    (byParent[0] || []).length
      ? (byParent[0] || []).map(f => folderRow(f, 0))
      : el('p', { class: 'muted' }, 'No folders yet.'),
    rootDrop);
  main.append(panel);
}
