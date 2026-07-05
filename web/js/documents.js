'use strict';

/* ---------------- documents list ---------------- */

/* the filter being edited/applied; survives re-renders */
let docFilter = { logic: 'and', query: '', conditions: [] };

async function viewDocuments(main) {
  const classes = await api('GET', '/api/classes');
  const usable = classes.filter(c => c.access);
  const saved = await api('GET', '/api/filters');
  const groups = await api('GET', '/api/groups');
  /* editors/admins may pick any user for the "hierarchy" filter; everyone
   * else can only filter by their own private hierarchy */
  const hierUsers = (me.is_admin || me.is_editor) ? await api('GET', '/api/users')
    : [{ id: me.id, username: me.username }];

  const layout = el('div', { class: 'docs-layout' });
  const sidebar = el('div', { class: 'docs-sidebar' });
  const content = el('div', { class: 'docs-content' });
  layout.append(sidebar, content);
  main.append(layout);

  /* ---- saved filter tree (per scope, drag & drop) ---- */

  function filterTree(scope) { // scope: {key, can_edit, group_id?, filters}
    const byParent = {};
    for (const f of scope.filters) (byParent[f.parent_id || 0] ||= []).push(f);
    for (const k in byParent) byParent[k].sort((a, b) => a.position - b.position || a.id - b.id);

    async function dropOn(e, parentId, position) {
      e.preventDefault();
      e.stopPropagation();
      const data = e.dataTransfer.getData('text/dms-filter');
      if (!data) return;
      const [srcScope, fid] = data.split(':');
      if (srcScope !== scope.key) return; // filters stay within their scope
      try {
        await api('PUT', '/api/filters/' + fid, { parent_id: parentId, position });
        render();
      } catch (err) { alert(err.message); }
    }

    function nodeRow(f, depth) {
      const row = el('div', {
        class: 'filter-node' + (f.is_folder ? ' folder' : ''),
        style: 'padding-left:' + (8 + depth * 16) + 'px',
        draggable: scope.can_edit ? 'true' : 'false',
        ondragstart: (e) => e.dataTransfer.setData('text/dms-filter', scope.key + ':' + f.id),
        ondragover: (e) => { e.preventDefault(); row.classList.add('drop'); },
        ondragleave: () => row.classList.remove('drop'),
        ondrop: (e) => {
          row.classList.remove('drop');
          // drop on a folder -> into it; on a filter -> before it
          if (f.is_folder) dropOn(e, f.id, 0);
          else dropOn(e, f.parent_id || 0, f.position);
        }
      },
        el('span', { class: 'filter-icon' }, f.is_folder ? '📁' : '🔍'),
        el('a', {
          href: '#', class: 'grow', onclick: (e) => {
            e.preventDefault();
            if (f.is_folder) return;
            docFilter = JSON.parse(JSON.stringify(f.definition || {}));
            docFilter.logic ||= 'and';
            docFilter.query ||= '';
            docFilter.conditions ||= [];
            render();
          }
        }, f.name),
        scope.can_edit ? el('button', {
          class: 'mini', title: 'Rename', onclick: async () => {
            const n = prompt('New name', f.name);
            if (!n || !n.trim()) return;
            await api('PUT', '/api/filters/' + f.id, { name: n.trim() });
            render();
          }
        }, '✎') : null,
        scope.can_edit ? el('button', {
          class: 'mini', title: 'Delete', onclick: async () => {
            if (!confirm('Delete "' + f.name + '"' + (f.is_folder ? ' and everything inside?' : '?'))) return;
            await api('DELETE', '/api/filters/' + f.id);
            render();
          }
        }, '✕') : null);
      const kids = (byParent[f.id] || []).map(k => nodeRow(k, depth + 1));
      return [row, kids];
    }

    const box = el('div', {
      class: 'filter-scope',
      ondragover: (e) => e.preventDefault(),
      ondrop: (e) => dropOn(e, 0, 1e9) // drop on the scope box -> root, at the end
    },
      el('div', { class: 'row', style: 'margin-bottom:4px' },
        el('strong', { class: 'grow', style: 'font-size:13px' }, scope.label),
        scope.can_edit ? el('button', {
          class: 'mini', title: 'New folder', onclick: async () => {
            const n = prompt('Folder name');
            if (!n || !n.trim()) return;
            await api('POST', '/api/filters', {
              name: n.trim(), is_folder: true,
              group_id: scope.group_id || 0, definition: '{}'
            });
            render();
          }
        }, '+ 📁') : null),
      (byParent[0] || []).length
        ? (byParent[0] || []).map(f => nodeRow(f, 0))
        : el('div', { class: 'muted', style: 'padding:2px 8px' }, 'no saved filters'));
    return box;
  }

  const scopes = [
    { key: 'p', label: 'My filters', can_edit: true, group_id: 0, filters: saved.personal },
    ...saved.groups.map(g => ({
      key: 'g' + g.group_id, label: g.group_name, can_edit: g.can_edit,
      group_id: g.group_id, filters: g.filters
    }))
  ];
  sidebar.append(el('div', { class: 'panel', style: 'padding:12px' },
    el('h2', { style: 'margin-bottom:8px' }, 'Saved filters'),
    scopes.map(filterTree),
    el('p', { class: 'muted', style: 'margin-top:8px' },
      'Drag & drop to reorder filters or move them into folders.')));

  /* ---- filter builder ---- */

  const qInput = el('input', { type: 'text', value: docFilter.query || '', placeholder: 'Free-text search: title, attributes, creator, class, file content (all versions)…' });
  qInput.addEventListener('keydown', e => { if (e.key === 'Enter') apply(); });
  const logicSel = el('select', { style: 'width:auto' },
    el('option', { value: 'and', selected: docFilter.logic !== 'or' }, 'match ALL conditions (AND)'),
    el('option', { value: 'or', selected: docFilter.logic === 'or' }, 'match ANY condition (OR)'));
  const condBox = el('div', {});

  function condRow(c) {
    const typeSel = el('select', { style: 'width:150px' },
      [['class', 'Document class'], ['attr', 'Attribute'], ['created_by', 'Created by'],
       ['created_at', 'Created at'], ['hierarchy', 'In group/user folder']]
        .map(([v, l]) => el('option', { value: v, selected: c.type === v }, l)));
    const fields = el('div', { class: 'row grow' });
    const row = el('div', { class: 'row cond-row' }, typeSel, fields,
      el('button', { class: 'mini', onclick: () => { row.remove(); } }, '✕'));

    function buildFields() {
      const t = typeSel.value;
      if (t === 'class') {
        const s = el('select', {}, classes.map(cl =>
          el('option', { value: cl.id, selected: c.class_id === cl.id }, cl.name)));
        setChildren(fields, s);
        row._get = () => ({ type: 'class', class_id: +s.value });
      } else if (t === 'attr') {
        const n = el('input', { type: 'text', placeholder: 'Attribute name', value: c.name || '', style: 'width:160px' });
        const op = el('select', { style: 'width:110px' },
          el('option', { value: 'contains', selected: c.op !== 'equals' }, 'contains'),
          el('option', { value: 'equals', selected: c.op === 'equals' }, 'equals'));
        const v = el('input', { type: 'text', placeholder: 'Value', value: c.value || '' });
        setChildren(fields, n, op, v);
        row._get = () => n.value.trim() ? { type: 'attr', name: n.value.trim(), op: op.value, value: v.value } : null;
      } else if (t === 'created_by') {
        const v = el('input', { type: 'text', placeholder: 'Username contains…', value: c.value || '' });
        setChildren(fields, v);
        row._get = () => v.value.trim() ? { type: 'created_by', value: v.value.trim() } : null;
      } else if (t === 'hierarchy') {
        const scopeSel = el('select', { style: 'width:90px' },
          el('option', { value: 'group', selected: c.scope !== 'user' }, 'Group'),
          el('option', { value: 'user', selected: c.scope === 'user' }, 'User'));
        const gSel = el('select', {}, groups.map(g =>
          el('option', { value: g.id, selected: c.scope !== 'user' && c.id === g.id }, g.name)));
        const uSel = el('select', { style: 'display:none' }, hierUsers.map(u =>
          el('option', { value: u.id, selected: c.scope === 'user' && c.id === u.id }, u.username)));
        function upd() {
          gSel.style.display = scopeSel.value === 'group' ? '' : 'none';
          uSel.style.display = scopeSel.value === 'user' ? '' : 'none';
        }
        scopeSel.addEventListener('change', upd);
        upd();
        setChildren(fields, scopeSel, gSel, uSel);
        row._get = () => ({
          type: 'hierarchy', scope: scopeSel.value,
          id: +(scopeSel.value === 'group' ? gSel.value : uSel.value)
        });
      } else {
        const f = el('input', { type: 'date', value: c.from || '', style: 'width:160px' });
        const t2 = el('input', { type: 'date', value: c.to || '', style: 'width:160px' });
        setChildren(fields, el('span', { class: 'muted' }, 'from'), f, el('span', { class: 'muted' }, 'to'), t2);
        row._get = () => (f.value || t2.value) ? { type: 'created_at', from: f.value, to: t2.value } : null;
      }
    }
    typeSel.addEventListener('change', buildFields);
    buildFields();
    condBox.append(row);
  }
  (docFilter.conditions || []).forEach(condRow);

  function collectFilter() {
    return {
      logic: logicSel.value,
      query: qInput.value.trim(),
      conditions: [...condBox.children].map(r => r._get()).filter(Boolean)
    };
  }

  const resultsBox = el('div', {});

  async function apply() {
    docFilter = collectFilter();
    resultsBox.replaceChildren(el('p', { class: 'muted' }, 'Searching…'));
    try {
      const docs = await api('POST', '/api/documents/search', docFilter);
      renderResults(docs);
    } catch (e) { resultsBox.replaceChildren(errBox(e.message)); }
  }

  function renderResults(docs) {
    const showScore = !!docFilter.query;
    resultsBox.replaceChildren(docs.length
      ? el('table', {},
          el('thead', {}, el('tr', {},
            el('th', {}, 'Title'), el('th', {}, 'Class'), el('th', {}, 'Versions'),
            el('th', {}, 'Created by'), el('th', {}, 'Created at'),
            showScore ? el('th', {}, 'Relevance') : null)),
          el('tbody', {}, docs.map(d =>
            el('tr', { class: 'click', onclick: () => nav('doc', d.id) },
              el('td', {}, el('strong', {}, d.title),
                d.content_matches && d.content_matches.length
                  ? el('div', { class: 'muted' }, 'match in file content: ' +
                      d.content_matches.map(v => 'v' + v).join(', '))
                  : null),
              el('td', {}, el('span', { class: 'pill gray' }, d.class_name)),
              el('td', {}, String(d.version_count)),
              el('td', {}, d.created_by),
              el('td', { class: 'muted' }, d.created_at),
              showScore ? el('td', {}, el('span', { class: 'pill' }, String(d.score))) : null))))
      : el('p', { class: 'muted' }, usable.length
          ? 'No documents match.'
          : 'You have no access to any document class yet. Ask an administrator or editor to grant you access.'));
  }

  async function saveFilterDialog() {
    const f = collectFilter();
    const dlg = el('dialog', {});
    const name = el('input', { type: 'text', placeholder: 'Filter name' });
    const editable = scopes.filter(s => s.can_edit);
    const scopeSel = el('select', {}, editable.map(s =>
      el('option', { value: s.group_id || 0 }, s.group_id ? 'Group: ' + s.label : 'Personal')));
    dlg.append(
      el('h2', {}, 'Save filter'),
      el('label', { class: 'fld' }, el('span', {}, 'Name *'), name),
      el('label', { class: 'fld' }, el('span', {}, 'Save for'), scopeSel),
      el('div', { class: 'row mt' },
        el('button', {
          class: 'btn', onclick: async () => {
            try {
              await api('POST', '/api/filters', {
                name: name.value.trim(), group_id: +scopeSel.value,
                definition: JSON.stringify(f)
              });
              dlg.close();
              render();
            } catch (e) { showErr(dlg, e); }
          }
        }, 'Save'),
        el('button', { class: 'btn secondary', onclick: () => dlg.close() }, 'Cancel')));
    document.body.append(dlg);
    dlg.addEventListener('close', () => dlg.remove());
    dlg.showModal();
  }

  content.append(el('div', { class: 'panel' },
    el('div', { class: 'row', style: 'margin-bottom:14px' },
      el('h2', { class: 'grow' }, 'Documents'),
      el('button', { class: 'btn', disabled: !usable.length, onclick: () => newDocDialog(usable) }, '+ New document')),
    el('div', { class: 'row', style: 'margin-bottom:10px' }, qInput),
    el('div', { class: 'row', style: 'margin-bottom:6px' },
      logicSel,
      el('button', { class: 'btn secondary small', onclick: () => condRow({ type: 'class' }) }, '+ Condition'),
      el('div', { class: 'grow' }),
      el('button', { class: 'btn secondary small', onclick: saveFilterDialog }, '💾 Save filter'),
      el('button', { class: 'btn small', onclick: apply }, 'Apply filter')),
    condBox,
    el('div', { class: 'mt' }, resultsBox)));

  triggerNewDocument = () => { if (usable.length) newDocDialog(usable); };
  focusSearchInput = () => qInput.focus();

  apply();
}

function newDocDialog(usable) {
  const dlg = el('dialog', {});
  const title = el('input', { type: 'text', placeholder: 'Document title' });
  const attrsBox = el('div', {});
  const fileInput = el('input', { type: 'file' });
  let attrFields = []; // {id, input, required, name}
  const clsSel = el('select', { onchange: loadAttrs },
    usable.map(c => el('option', { value: c.id }, c.name)));

  const prefillNote = el('p', { class: 'muted', style: 'display:none' });

  async function loadAttrs() {
    attrsBox.replaceChildren(el('p', { class: 'muted' }, 'Loading attributes…'));
    const cls = await api('GET', '/api/classes/' + clsSel.value);
    attrFields = cls.attrs.map(a => {
      const input = attrInput(a, '');
      return { id: a.id, input, required: a.required, name: a.name, inherited: a.inherited, from: a.from_class };
    });
    setChildren(attrsBox,
      attrFields.length ? el('h3', {}, 'Attributes') : null,
      attrFields.map(f => el('label', { class: 'fld' },
        el('span', {}, f.name + (f.required ? ' *' : '') + (f.inherited ? ' (from ' + f.from + ')' : '')),
        f.input)));
    prefill(); /* re-detect for the newly selected class */
  }

  /* detect prefillable attribute values in the chosen file */
  async function prefill() {
    prefillNote.style.display = 'none';
    const f = fileInput.files[0];
    if (!f || !attrFields.length) return;
    try {
      const r = await api('POST', '/api/prefill', {
        class_id: +clsSel.value, filename: f.name, data: await fileToB64(f)
      });
      let n = 0;
      for (const af of attrFields) {
        const v = r.attrs[af.id];
        if (v === undefined || af.input.value) continue; /* never overwrite user input */
        af.input.value = v;
        af.input.classList.add('prefilled');
        n++;
      }
      if (n) {
        prefillNote.textContent = '✨ ' + n + ' attribute' + (n > 1 ? 's' : '') +
          ' automatically prefilled from the file — please verify.';
        prefillNote.style.display = '';
      }
    } catch { /* prefill is best-effort */ }
  }
  fileInput.addEventListener('change', prefill);

  dlg.append(
    el('h2', {}, 'New document'),
    el('label', { class: 'fld' }, el('span', {}, 'Document class'), clsSel),
    el('label', { class: 'fld' }, el('span', {}, 'Title *'), title),
    attrsBox,
    el('label', { class: 'fld mt' }, el('span', {}, 'Initial file (optional — becomes version 1)'), fileInput),
    prefillNote,
    el('div', { class: 'row mt' },
      el('button', { class: 'btn', onclick: submit }, 'Create'),
      el('button', { class: 'btn secondary', onclick: () => dlg.close() }, 'Cancel')));

  async function submit() {
    try {
      const body = { class_id: +clsSel.value, title: title.value.trim(), attrs: {} };
      for (const f of attrFields) body.attrs[f.id] = f.input.value;
      if (fileInput.files[0]) {
        body.file = {
          filename: fileInput.files[0].name,
          data: await fileToB64(fileInput.files[0])
        };
      }
      const r = await api('POST', '/api/documents', body);
      dlg.close();
      nav('doc', r.id);
    } catch (e) { showErr(dlg, e); }
  }

  document.body.append(dlg);
  dlg.addEventListener('close', () => dlg.remove());
  dlg.showModal();
  loadAttrs();
}

/* ---------------- document preview ---------------- */

const PREVIEWABLE = ['csv', 'txt', 'md', 'pdf', 'png', 'jpg', 'jpeg', 'gif', 'mp4', 'mp3'];
const PREVIEW_MIME = {
  pdf: 'application/pdf', png: 'image/png', jpg: 'image/jpeg', jpeg: 'image/jpeg',
  gif: 'image/gif', mp4: 'video/mp4', mp3: 'audio/mpeg'
};

function parseCsv(text) {
  const rows = [];
  let row = [], cell = '', q = false;
  for (let i = 0; i < text.length; i++) {
    const c = text[i];
    if (q) {
      if (c === '"') {
        if (text[i + 1] === '"') { cell += '"'; i++; } else q = false;
      } else cell += c;
    } else if (c === '"') q = true;
    else if (c === ',') { row.push(cell); cell = ''; }
    else if (c === '\n') { row.push(cell); cell = ''; rows.push(row); row = []; }
    else if (c !== '\r') cell += c;
  }
  if (cell.length || row.length) { row.push(cell); rows.push(row); }
  return rows.filter(r => r.length > 1 || (r[0] || '').trim() !== '');
}

/* minimal markdown renderer: headings, lists, code fences, inline styles */
function renderMarkdown(text) {
  const esc = s => s.replace(/&/g, '&amp;').replace(/</g, '&lt;')
                    .replace(/>/g, '&gt;').replace(/"/g, '&quot;');
  const inline = s => s
    .replace(/`([^`]+)`/g, '<code>$1</code>')
    .replace(/\*\*([^*]+)\*\*/g, '<strong>$1</strong>')
    .replace(/\*([^*]+)\*/g, '<em>$1</em>')
    .replace(/\[([^\]]+)\]\((https?:[^)\s]+)\)/g,
             '<a href="$2" target="_blank" rel="noopener">$1</a>');
  let html = '', inCode = false, listType = null;
  const closeList = () => { if (listType) { html += '</' + listType + '>'; listType = null; } };
  for (const line of text.split('\n')) {
    if (line.startsWith('```')) {
      closeList();
      html += inCode ? '</code></pre>' : '<pre><code>';
      inCode = !inCode;
      continue;
    }
    if (inCode) { html += esc(line) + '\n'; continue; }
    const h = line.match(/^(#{1,6})\s+(.*)/);
    if (h) { closeList(); const n = h[1].length; html += '<h' + n + '>' + inline(esc(h[2])) + '</h' + n + '>'; continue; }
    const ul = line.match(/^\s*[-*]\s+(.*)/);
    const ol = line.match(/^\s*\d+[.)]\s+(.*)/);
    if (ul || ol) {
      const t = ul ? 'ul' : 'ol';
      if (listType !== t) { closeList(); html += '<' + t + '>'; listType = t; }
      html += '<li>' + inline(esc((ul || ol)[1])) + '</li>';
      continue;
    }
    if (!line.trim()) { closeList(); continue; }
    closeList();
    html += '<p>' + inline(esc(line)) + '</p>';
  }
  if (inCode) html += '</code></pre>';
  closeList();
  const box = el('div', { class: 'md' });
  box.innerHTML = html;
  return box;
}

/* ---------------- document detail ---------------- */

async function viewDocument(main, id) {
  const d = await api('GET', '/api/documents/' + id);

  /* --- header / attributes --- */
  const titleInput = el('input', { type: 'text', value: d.title, style: 'font-size:17px;font-weight:600' });
  const attrInputs = d.attrs.map(a => {
    const input = attrInput(a, a.value);
    if (a.violates) input.classList.add('invalid');
    return { id: a.id, input, name: a.name, required: a.required,
             violates: a.violates, violation_reason: a.violation_reason };
  });

  const attrPanel = el('div', { class: 'panel' },
    el('div', { class: 'row', style: 'margin-bottom:10px' },
      el('button', { class: 'btn secondary small', onclick: () => nav('documents') }, '← Back'),
      el('span', { class: 'pill gray' }, d.class_name),
      el('span', { class: 'muted' }, 'created ' + d.created_at + ' by ' + d.created_by),
      me.is_admin ? el('button', {
        class: 'btn danger small', style: 'margin-left:auto',
        onclick: async () => {
          if (!confirm('Delete this document and all its versions?')) return;
          await api('DELETE', '/api/documents/' + id);
          nav('documents');
        }
      }, 'Delete') : null),
    el('label', { class: 'fld' }, el('span', {}, 'Title'), titleInput),
    attrInputs.length ? el('h3', {}, 'Attributes') : null,
    attrInputs.map(a => el('label', { class: 'fld' },
      el('span', {}, a.name + (a.required ? ' *' : '')), a.input,
      a.violates ? el('div', { class: 'attr-violation' }, '⚠ ' + a.violation_reason) : null)),
    el('button', { class: 'btn', onclick: saveAttrs }, 'Save changes'));

  async function saveAttrs() {
    try {
      const body = { title: titleInput.value.trim(), attrs: {} };
      for (const a of attrInputs) body.attrs[a.id] = a.input.value;
      await api('PUT', '/api/documents/' + id, body);
      nav('doc', id);
    } catch (e) { showErr(attrPanel, e); }
  }

  /* --- versions --- */
  const fileInput = el('input', { type: 'file', style: 'width:auto' });
  const verPanel = el('div', { class: 'panel' },
    el('h2', {}, 'Versions'),
    d.versions.length
      ? el('table', {},
          el('thead', {}, el('tr', {},
            el('th', {}, 'Version'), el('th', {}, 'File'), el('th', {}, 'Size'),
            el('th', {}, 'Uploaded by'), el('th', {}, 'Uploaded at'), el('th', {}, ''))),
          el('tbody', {}, d.versions.map(v =>
            el('tr', {},
              el('td', {}, 'v' + v.version),
              el('td', {}, v.filename),
              el('td', {}, fmtSize(v.size)),
              el('td', {}, v.uploaded_by),
              el('td', { class: 'muted' }, v.uploaded_at),
              el('td', {}, el('div', { class: 'row' },
                el('button', {
                  class: 'btn secondary small',
                  onclick: () => showPreview(v)
                }, 'Preview'),
                el('button', {
                  class: 'btn secondary small',
                  onclick: () => download(v)
                }, 'Download')))))))
      : el('p', { class: 'muted' }, 'No file versions yet.'),
    el('div', { class: 'row mt' },
      fileInput,
      el('button', { class: 'btn', onclick: upload }, 'Upload new version')),
    el('p', { class: 'muted mt' }, 'Uploading a new version never changes the document attributes.'));

  /* --- preview --- */
  const prevBox = el('div', { class: 'preview-box' });
  const prevPanel = el('div', { class: 'panel' }, el('h2', {}, 'Preview'), prevBox);

  async function showPreview(v) {
    prevBox.replaceChildren(el('p', { class: 'muted' }, 'Loading preview…'));
    const head = el('p', { class: 'muted', style: 'margin-bottom:10px' },
      'v' + v.version + ' — ' + v.filename);
    const ext = (v.filename.split('.').pop() || '').toLowerCase();
    try {
      if (!PREVIEWABLE.includes(ext))
        throw new Error('No preview available for this file type (.' + ext +
                        '). Supported: ' + PREVIEWABLE.join(', ') + '. Please download the file instead.');
      const res = await fetch('/api/documents/' + id + '/versions/' + v.version + '/download',
        { headers: { 'Authorization': 'Bearer ' + token } });
      if (!res.ok) throw new Error('the file could not be loaded (' + res.status + ')');
      if (PREVIEW_MIME[ext]) {
        const blob = new Blob([await res.arrayBuffer()], { type: PREVIEW_MIME[ext] });
        const url = URL.createObjectURL(blob);
        if (ext === 'pdf')
          prevBox.replaceChildren(head,
            el('iframe', { class: 'preview-pdf', src: url, title: v.filename }));
        else if (ext === 'mp4')
          prevBox.replaceChildren(head,
            el('video', { class: 'preview-media', src: url, controls: 'controls' }));
        else if (ext === 'mp3')
          prevBox.replaceChildren(head,
            el('audio', { style: 'width:100%', src: url, controls: 'controls' }));
        else /* png / jpg / jpeg / gif (animations play natively) */
          prevBox.replaceChildren(head,
            el('img', { class: 'preview-media', src: url, alt: v.filename }));
        return;
      }
      let text = await res.text();
      let note = null;
      if (text.length > 500000) {
        text = text.slice(0, 500000);
        note = el('p', { class: 'muted mt' }, 'Preview truncated — download the file for the full content.');
      }
      let content;
      if (ext === 'csv') {
        const rows = parseCsv(text);
        if (!rows.length) throw new Error('the CSV file is empty');
        content = el('div', { class: 'preview-scroll' }, el('table', {},
          el('thead', {}, el('tr', {}, rows[0].map(c => el('th', {}, c)))),
          el('tbody', {}, rows.slice(1).map(r => el('tr', {}, r.map(c => el('td', {}, c)))))));
      } else if (ext === 'md') {
        content = el('div', { class: 'preview-scroll' }, renderMarkdown(text));
      } else {
        content = el('pre', { class: 'preview-text' }, text);
      }
      setChildren(prevBox, head, content, note);
    } catch (e) {
      prevBox.replaceChildren(head, errBox('Preview not possible: ' + (e.message || e)));
    }
  }

  if (d.versions.length) showPreview(d.versions[0]); /* latest version first */
  else prevBox.append(el('p', { class: 'muted' }, 'No file to preview yet — upload a version first.'));

  async function upload() {
    try {
      const f = fileInput.files[0];
      if (!f) throw new Error('choose a file first');
      await api('POST', '/api/documents/' + id + '/versions', {
        filename: f.name, data: await fileToB64(f)
      });
      nav('doc', id);
    } catch (e) { showErr(verPanel, e); }
  }

  async function download(v) {
    const res = await fetch('/api/documents/' + id + '/versions/' + v.version + '/download',
      { headers: { 'Authorization': 'Bearer ' + token } });
    if (!res.ok) return;
    const blob = await res.blob();
    const a = el('a', { href: URL.createObjectURL(blob), download: v.filename });
    a.click();
    URL.revokeObjectURL(a.href);
  }

  /* --- linked documents --- */
  const linkPanel = d.links.length ? el('div', { class: 'panel' },
    el('h2', {}, 'Linked documents'),
    el('table', {},
      el('thead', {}, el('tr', {},
        el('th', {}, 'Title'), el('th', {}, 'Class'), el('th', {}, 'Link'))),
      el('tbody', {}, d.links.map(l =>
        el('tr', { class: 'click', onclick: () => nav('doc', l.id) },
          el('td', {}, el('strong', {}, l.title)),
          el('td', {}, el('span', { class: 'pill gray' }, l.class_name)),
          el('td', { class: 'muted' },
            l.direction === 'out' ? 'linked from this document' : 'links to this document')))))) : null;

  /* --- folder placements (per group, plus the caller's own private hierarchy) --- */
  const writeGroups = (me.groups || []).filter(g => g.access === 'write' || me.is_admin);
  const adminGroups = me.is_admin ? await api('GET', '/api/groups') : null;
  const fileGroups = me.is_admin
    ? adminGroups.map(g => ({ id: g.id, name: g.name }))
    : writeGroups;
  const folderPanel = el('div', { class: 'panel' },
    el('h2', {}, 'Folders'),
    d.folders.length
      ? el('p', { class: 'muted', style: 'margin-bottom:8px' }, 'This document is filed in: ',
          d.folders.map(f => el('span', { class: 'pill gray' },
            (f.group_id ? f.group_name : 'my folders (' + f.user_name + ')') + ' / ' + f.folder_name)))
      : el('p', { class: 'muted', style: 'margin-bottom:8px' }, 'This document is not filed in any folder yet.'),
    await Promise.all([{ id: me.id, name: 'My folders', personal: true }, ...fileGroups].map(async g => {
      let tree;
      try {
        tree = await api('GET', g.personal ? '/api/users/' + g.id + '/folders' : '/api/groups/' + g.id + '/folders');
      } catch { return null; }
      if (!tree.folders.length) return null;
      const cur = g.personal ? d.folders.find(f => f.user_id === g.id) : d.folders.find(f => f.group_id === g.id);
      const sel = el('select', {
        style: 'width:260px',
        onchange: async () => {
          try {
            await api('PUT', '/api/documents/' + id + '/folder',
              { ...(g.personal ? { user_id: g.id } : { group_id: g.id }), folder_id: +sel.value });
            nav('doc', id);
          } catch (e) { showErr(folderPanel, e); }
        }
      },
        el('option', { value: 0 }, '— not filed —'),
        folderOptions(tree.folders, cur ? cur.folder_id : 0));
      return el('div', { class: 'row', style: 'margin-bottom:6px' },
        el('span', { style: 'width:160px' }, g.name), sel);
    })).then(rows => rows.filter(Boolean).length ? rows : el('p', { class: 'muted' },
      'You need write access to a group (or a folder in your own private hierarchy) to file documents.')));

  /* --- workflows --- */
  const wfPanel = el('div', { class: 'panel' },
    el('h2', {}, 'Workflows'),
    d.workflows.length
      ? el('div', { class: 'row' }, d.workflows.map(w =>
          el('button', {
            class: 'btn secondary',
            onclick: async () => {
              try {
                await api('POST', '/api/documents/' + id + '/workflows/' + w.id + '/start');
                nav('doc', id);
              } catch (e) { showErr(wfPanel, e); }
            }
          }, '▶ Start "' + w.name + '"')))
      : el('p', { class: 'muted' }, 'No workflows apply to this document\'s class.'),
    d.instances.map(inst => {
      const instAction = async (method, path, confirmMsg) => {
        if (confirmMsg && !confirm(confirmMsg)) return;
        try { await api(method, path); nav('doc', id); }
        catch (e) { showErr(wfPanel, e); }
      };
      return el('div', { class: 'mt' },
        el('div', { class: 'row' },
          el('strong', {}, inst.name),
          el('span', { class: 'pill ' + (inst.status === 'completed' ? 'green' : inst.status === 'cancelled' ? 'gray' : 'amber') }, inst.status),
          el('span', { class: 'muted grow' }, 'started ' + inst.started_at + ' by ' + inst.started_by),
          inst.status === 'active' ? el('button', {
            class: 'btn secondary small',
            onclick: () => instAction('POST', '/api/instances/' + inst.id + '/cancel',
              'Cancel this workflow instance?')
          }, 'Cancel') : null,
          el('button', {
            class: 'btn secondary small',
            onclick: () => instAction('POST', '/api/instances/' + inst.id + '/restart',
              'Restart this workflow instance? All steps become pending again.')
          }, 'Restart'),
          (me.is_admin || inst.started_by === me.username) ? el('button', {
            class: 'btn danger small',
            onclick: () => instAction('DELETE', '/api/instances/' + inst.id,
              'Delete this workflow instance?')
          }, 'Delete') : null),
        inst.steps.map((s, si) =>
          el('div', { class: 'step' + (s.status === 'done' ? ' done' : s.current ? ' current' : '') },
            el('div', { class: 'dot' }, s.status === 'done' ? '✓' : String(s.idx + 1)),
            el('div', { class: 'grow' },
              el('div', {}, el('strong', {}, s.name), ' ',
                el('span', { class: 'pill gray' }, 'group: ' + s.group),
                (si > 0 && inst.steps[si - 1].stage === s.stage) || (inst.steps[si + 1] && inst.steps[si + 1].stage === s.stage)
                  ? el('span', { class: 'pill' }, '∥ parallel') : null,
                s.requires_link ? el('span', { class: 'pill amber' }, '🔗 requires linked document') : null),
              s.description ? el('div', { class: 'muted' }, s.description) : null,
              s.linked_document_id
                ? el('div', { class: 'muted' }, 'linked: ',
                    el('a', { href: '#', onclick: (e) => { e.preventDefault(); nav('doc', s.linked_document_id); } },
                      s.linked_document_title))
                : null,
              s.status === 'done'
                ? el('div', { class: 'muted' }, 'completed by ' + s.completed_by + ' at ' + s.completed_at)
                : null),
            s.can_complete
              ? el('div', { class: 'row' },
                  el('button', {
                    class: 'btn small',
                    onclick: async () => {
                      if (s.requires_link) { completeLinkDialog(inst, id, s.idx); return; }
                      try {
                        await api('POST', '/api/instances/' + inst.id + '/complete', { step_idx: s.idx });
                        nav('doc', id);
                      } catch (e) { showErr(wfPanel, e); }
                    }
                  }, s.requires_link ? 'Complete step…' : 'Complete step'),
                  s.back_to ? el('button', {
                    class: 'btn secondary small',
                    onclick: async () => {
                      if (!confirm('Send the workflow back to step "' + s.back_to + '"?')) return;
                      try {
                        await api('POST', '/api/instances/' + inst.id + '/complete',
                          { step_idx: s.idx, back: true });
                        nav('doc', id);
                      } catch (e) { showErr(wfPanel, e); }
                    }
                  }, '↩ Back to "' + s.back_to + '"') : null)
              : (s.current ? el('span', { class: 'muted' }, 'waiting for group "' + s.group + '"') : null))));
    }));

  main.append(...[attrPanel, verPanel, prevPanel, folderPanel, linkPanel, wfPanel].filter(Boolean));
}

/* flatten a folder list into indented <option>s (tree order) */
function folderOptions(folders, selectedId) {
  const byParent = {};
  for (const f of folders) (byParent[f.parent_id || 0] ||= []).push(f);
  const out = [];
  (function walk(pid, depth) {
    for (const f of (byParent[pid] || [])) {
      out.push(el('option', { value: f.id, selected: f.id === selectedId },
        ' '.repeat(depth * 3) + f.name));
      walk(f.id, depth + 1);
    }
  })(0, 0);
  return out;
}

/* complete a link-step: pick an existing document or upload a new one */
async function completeLinkDialog(inst, docId, stepIdx) {
  const dlg = el('dialog', {});
  const docs = (await api('GET', '/api/documents')).filter(x => x.id !== docId);
  const classes = (await api('GET', '/api/classes')).filter(c => c.access);

  const docSel = el('select', {},
    el('option', { value: 0 }, '— choose a document —'),
    docs.map(x => el('option', { value: x.id }, x.title + ' (' + x.class_name + ')')));
  const clsSel = el('select', {},
    el('option', { value: 0 }, '— choose a class —'),
    classes.map(c => el('option', { value: c.id }, c.name)));
  const title = el('input', { type: 'text', placeholder: 'Title of the new document' });
  const fileInput = el('input', { type: 'file' });

  dlg.append(
    el('h2', {}, 'Complete step — link a document'),
    el('p', { class: 'muted', style: 'margin-bottom:12px' },
      'This step requires that another document is linked, e.g. an additionally uploaded file.'),
    el('h3', {}, 'Link an existing document'),
    el('label', { class: 'fld' }, docSel),
    el('h3', {}, '… or upload a new document and link it'),
    el('label', { class: 'fld' }, el('span', {}, 'Document class'), clsSel),
    el('label', { class: 'fld' }, el('span', {}, 'Title'), title),
    el('label', { class: 'fld' }, el('span', {}, 'File'), fileInput),
    el('div', { class: 'row mt' },
      el('button', { class: 'btn', onclick: submit }, 'Link & complete step'),
      el('button', { class: 'btn secondary', onclick: () => dlg.close() }, 'Cancel')));

  async function submit() {
    try {
      let linkId = +docSel.value;
      if (!linkId) {
        if (!(+clsSel.value) || !title.value.trim())
          throw new Error('choose an existing document, or provide class and title for a new one');
        const body = { class_id: +clsSel.value, title: title.value.trim(), attrs: {} };
        if (fileInput.files[0]) {
          body.file = { filename: fileInput.files[0].name, data: await fileToB64(fileInput.files[0]) };
        }
        linkId = (await api('POST', '/api/documents', body)).id;
      }
      await api('POST', '/api/instances/' + inst.id + '/complete',
        { link_document_id: linkId, step_idx: stepIdx });
      dlg.close();
      nav('doc', docId);
    } catch (e) { showErr(dlg, e); }
  }

  document.body.append(dlg);
  dlg.addEventListener('close', () => dlg.remove());
  dlg.showModal();
}
