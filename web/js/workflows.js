'use strict';

/* ---------------- workflows ---------------- */

async function downloadDslDocs() {
  const res = await fetch('/api/workflow-dsl.md', { headers: { 'Authorization': 'Bearer ' + token } });
  if (!res.ok) return;
  const blob = await res.blob();
  const a = el('a', { href: URL.createObjectURL(blob), download: 'workflow-dsl.md' });
  a.click();
  URL.revokeObjectURL(a.href);
}

function wfAutostartSummary(w) {
  const parts = [];
  if (w.autostart_upload) parts.push('on upload');
  for (const c of w.autostart_conds) parts.push(c.attribute + ' = "' + c.equals + '"');
  return parts.join(', ');
}

async function viewWorkflows(main, editId) {
  const wfs = await api('GET', '/api/workflows');
  const canEdit = me.is_editor || me.is_admin;

  const listPanel = el('div', { class: 'panel' },
    el('div', { class: 'row', style: 'margin-bottom:14px' },
      el('h2', { class: 'grow' }, 'Workflows'),
      el('button', { class: 'btn secondary', onclick: downloadDslDocs }, '⬇ DSL documentation'),
      canEdit ? el('button', { class: 'btn', onclick: () => nav('workflows', 'new') }, '+ New workflow') : null),
    el('p', { class: 'muted', style: 'margin-bottom:12px' },
      'Workflows are standalone entities written in the DMS workflow language. They can be bound to a document class, started manually on a document, or started automatically on upload / when attributes have certain values.'),
    wfs.length
      ? el('table', {},
          el('thead', {}, el('tr', {},
            el('th', {}, 'Name'), el('th', {}, 'Class'), el('th', {}, 'Auto-start'),
            el('th', {}, 'Steps'), el('th', {}, 'Instances'), canEdit ? el('th', {}, '') : null)),
          el('tbody', {}, wfs.map(w => el('tr', {},
            el('td', {}, el('strong', {}, w.name),
              w.title && w.title !== w.name ? el('div', { class: 'muted' }, w.title) : null),
            el('td', {}, w.class_name
              ? el('span', { class: 'pill gray' }, w.class_name)
              : el('span', { class: 'muted' }, 'any')),
            el('td', {}, wfAutostartSummary(w) || el('span', { class: 'muted' }, 'manual only')),
            el('td', {}, w.steps.map(s => s.name + (s.requires_link ? ' 🔗' : '')).join(' → ')),
            el('td', {}, String(w.instance_count)),
            canEdit ? el('td', {}, el('button', {
              class: 'btn secondary small', onclick: () => nav('workflows', w.id)
            }, 'Edit')) : null))))
      : el('p', { class: 'muted' }, 'No workflows defined yet.'));
  main.append(listPanel);

  if (canEdit && editId) main.append(await workflowEditor(editId === 'new' ? null : editId));
}

async function workflowEditor(wid) {
  const wf = wid ? await api('GET', '/api/workflows/' + wid) : null;
  const name = el('input', { type: 'text', value: wf ? wf.name : '', placeholder: 'Workflow name' });
  const script = el('textarea', { class: 'code', style: 'min-height:260px', placeholder:
    'workflow "Invoice Approval"\n\n' +
    'class "Invoice"                -- optional: bind to a document class\n\n' +
    'autostart "upload"             -- optional auto-start triggers\n' +
    'autostart "attribute" {\n  attribute = "Status"\n  equals    = "approved"\n}\n\n' +
    'step "Review" {\n  group       = "accounting"\n  description = "Check the numbers"\n}\n\n' +
    'step "Attach delivery note" {\n  group = "accounting"\n  link  = "required"\n}' });
  if (wf) script.value = wf.script;

  const panel = el('div', { class: 'panel' },
    el('h2', {}, wid ? 'Edit workflow "' + wf.name + '"' : 'New workflow'),
    el('label', { class: 'fld' }, el('span', {}, 'Name *'), name),
    el('label', { class: 'fld' }, el('span', {}, 'Script (see the downloadable DSL documentation)'), script),
    el('div', { class: 'row mt' },
      el('button', { class: 'btn', onclick: save }, wid ? 'Save workflow' : 'Create workflow'),
      el('button', { class: 'btn secondary', onclick: () => nav('workflows') }, 'Close'),
      el('button', { class: 'btn secondary', onclick: downloadDslDocs }, '⬇ DSL documentation'),
      wid ? el('button', {
        class: 'btn danger', style: 'margin-left:auto',
        onclick: async () => {
          if (!confirm('Delete this workflow? Already started instances keep running.')) return;
          try { await api('DELETE', '/api/workflows/' + wid); nav('workflows'); }
          catch (e) { showErr(panel, e); }
        }
      }, 'Delete workflow') : null));

  async function save() {
    try {
      const body = { name: name.value.trim(), script: script.value };
      const r = wid
        ? await api('PUT', '/api/workflows/' + wid, body)
        : await api('POST', '/api/workflows', body);
      nav('workflows', r.id);
    } catch (e) { showErr(panel, e); }
  }

  return panel;
}
