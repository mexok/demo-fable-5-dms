'use strict';

let preDocsView = null;        // view to return to when leaving the documentation

/* ---------------- built-in documentation ---------------- */

function toggleDocs() {
  if (view.name === 'docs') { view = preDocsView || { name: 'documents' }; render(); }
  else { preDocsView = view; nav('docs'); }
}

const HELP_SHORT = {
  documents: 'Search, filter and manage documents — every document is an instance of a document class.',
  folders: 'Browse the group folder hierarchies, and your own private folder hierarchy.',
  classes: 'Document classes define attributes, permissions, default folders and workflows. Editors manage them here.',
  workflows: 'Workflows are step-by-step approval processes written in a small DSL, optionally bound to a document class.',
  admin: 'Manage users and groups: roles, group membership, folder access and filter-editor rights.',
  notifications: 'Notifications about documents and workflows for the classes you subscribed to.',
};

function helpBox(key) {
  const short = HELP_SHORT[key];
  if (!short) return null;
  const body = el('div', { class: 'help-body hidden' }, short + ' ',
    el('a', {
      href: '#', onclick: (e) => { e.preventDefault(); preDocsView = view; nav('docs', key); }
    }, 'Full documentation →'));
  const btn = el('button', {
    class: 'mini help-toggle', title: 'Help for this section',
    onclick: () => body.classList.toggle('hidden')
  }, '❓');
  return el('div', { class: 'help-box' }, btn, body);
}

const DOC_OVERVIEW = `# DMS — overview

DMS is a document management system. Every document is an **instance of a
document class** (like an object of a class in OOP): the class defines which
attributes a document carries, who may use it, and which folder(s) new
documents are filed into automatically.

## Main areas

* **Documents** — search, view and upload documents.
* **Folders** — per-group filing hierarchies, plus your own private one.
* **Classes** — attribute/permission/workflow definitions (editors).
* **Workflows** — step-by-step approval processes (editors).
* **Administration** — users & groups (administrators).
* **Notifications** — updates for document classes you subscribed to.

## Roles

* **Administrator** — can do everything, bypasses all permission checks.
* **Editor** — may define and edit document classes and workflows.
* Everyone else is a regular **user**, scoped to the classes/groups they were
  given access to.

## Example: from zero to a filed invoice

1. An administrator creates the **Finance** group and adds Alice to it.
2. An editor creates the **Invoice** class with a required *enum* attribute
   "Status" (\`open\`, \`paid\`) and sets its default folder for the Finance
   group to "Invoices". The editor allows the Finance group to use the class.
3. Alice opens **Documents → + New document**, picks *Invoice*, uploads a
   PDF. DMS scans the file and may prefill "Status" automatically.
4. The new invoice appears in **Folders → Finance → Invoices** — no manual
   filing needed.
`;

const DOC_DOCUMENTS = `# Documents & search

The Documents tab is both the document list and a full search view.

## Creating a document

Click **+ New document**, pick a document class, fill in the required
attributes (marked with *) and optionally attach a first file. If the class
defines an attribute the uploaded file appears to contain (e.g. a line
\`Invoice Number: 4711\` or a CSV header), DMS prefills it for you — verify
prefilled fields before saving.

## Filtering

Combine any number of conditions with **AND**/**OR**:

* **Document class** — matches the class itself and its subclasses.
* **Attribute** — *contains* or *equals* a value.
* **Created by** — creator username contains…
* **Created at** — a date range.
* **In group/user folder** — the document sits anywhere in a group's or a
  user's folder hierarchy (e.g. "everything in Finance", or "everything in
  my own private folders").

The **free-text search box** additionally matches the title, attribute
values, creator name, creation date, class name **and the text content of
uploaded files — including older versions**. Results are ranked so title
matches outrank content matches, and the latest version outranks older ones.

### Example

To find all paid invoices from 2026 that mention "overdue" in the file text:
set a class condition on *Invoice*, an attribute condition
\`Status equals paid\`, a created-at range covering 2026, AND-combine them,
and type \`overdue\` into the search box.

## Saved filters

Click **💾 Save filter** to keep the current conditions — personally, or
(if you're a filter editor for that group) assigned to a group so every
member can reuse it. Saved filters live in a drag & drop hierarchy in the
sidebar: drag a filter onto a folder to file it inside, or onto another
filter to reorder it.
`;

const DOC_FOLDERS = `# Folders

Folders work like a filesystem: folders contain sub-folders and documents.

* Every **group** has its own folder hierarchy, visible to its members.
  Members with **write** access can create/rename/delete folders and file
  documents (drag & drop); **read** members can only browse.
* Every **user** additionally has a **private** folder hierarchy that no one
  else can see (administrators excepted) — pick "👤 My folders" from the
  dropdown at the top of the tab.
* A document class can define a **default folder** per group and/or per
  user; matching new documents are filed there automatically on creation.
  The same document can sit in a completely different folder for each
  target — e.g. an invoice in Finance's "Invoices" and in a different
  Warehouse folder at the same time.
* Deleting a folder moves its contents up to the parent folder.

### Example

Drag a document row onto a folder in the tree to file it there; drop it on
the banner at the bottom to unfile it. From a document's own page, the
**Folders** panel lets you pick a folder per group (and for your private
hierarchy) from a dropdown instead.
`;

const DOC_CLASSES = `# Document classes

A document class defines the shape of the documents that use it: its
**attributes**, who may use it (**permissions**), its **default folders**,
and which **workflows** apply to it. Classes can **inherit** from another
class — a child class gains all attributes, folders and applicable
workflows of its ancestors. Once a document is created its class can never
be changed.

## Attribute types

\`text\`, \`date\`, \`int\` (whole numbers), \`uint\` (non-negative whole
numbers), \`float\` (decimals) and \`enum\` (a fixed list of allowed values).
Numeric types optionally take a **min**/**max** range; enum attributes
require at least one allowed value.

## Attribute violations

If a class's constraints are tightened after documents already exist (e.g.
you lower the maximum, or remove an enum value), those documents' stored
values can end up violating the new rule. The class editor's **Attribute
violations** section lists every such document so you can go fix it up.

### Example

An "Invoice" class has a \`uint\` attribute "Amount" with max 10000. If you
later lower the max to 5000, invoices with Amount > 5000 show up under
Attribute violations, and their document page shows a ⚠ warning next to the
field until it's corrected.
`;

const DOC_WORKFLOWS = `# Workflows

Workflows are standalone entities written in a small Lua-like DSL. A
workflow can be bound to a document class (\`class "Invoice"\`) so it only
applies to documents of that class and its subclasses, or left unbound to
apply to any document. Steps must be completed, in order, by a member of
the step's user group; administrators may always complete a step.

* **Auto-start** on document upload/new version, or when an attribute
  reaches a certain value.
* **Parallel steps** (a \`parallel { … }\` block) can be completed in any
  order; the workflow advances once all of them are done.
* **Loop-back** (\`back = "Step"\`) lets the assignee send the workflow back
  to an earlier step instead of completing the current one.
* **Link steps** (\`link = "required"\`) require linking another document —
  an existing one, or a newly uploaded one — to complete the step.
* Instances can be **cancelled**, **restarted** or **deleted** from the
  document page.

The full DSL reference is downloadable from the Workflows tab
(**⬇ DSL documentation**).

### Example

\`\`\`
workflow "Invoice Approval"
class "Invoice"
autostart "upload"

step "Review" { group = "accounting" }
step "Approve" { group = "management", back = "Review" }
\`\`\`

This starts automatically whenever an invoice is uploaded; accounting
reviews it, then management approves it — or sends it back to Review.
`;

const DOC_ADMIN = `# Administration

Administrators manage users and groups here.

* **Groups** gate folder hierarchies, workflow steps and class access.
  Deleting a group removes its folders and filters.
* **Users** belong to zero or more groups; each membership carries **read**
  or **write** access to that group's folders. The **filter editor** right
  (who may edit a group's saved filters) is granted separately from
  membership. Roles: **administrator** (everything) and **editor** (manages
  classes and workflows).

### Example

To let Alice review invoices but not edit the folder structure, add her to
Finance with **read** access; to let her also reorganize the Finance
folders, use **read + write** instead.
`;

const DOC_NOTIFICATIONS = `# Notifications

Click **🔔 Notify me** on a class (in the Classes tab) to subscribe. You'll
then be notified about new documents of that class, new versions, workflow
starts (manual and automatic), step/workflow completions, loop-backs, and
instance cancel/restart/delete — except for actions you performed yourself.
Unread notifications show a badge on the Notifications tab.
`;

const DOC_SHORTCUTS = `# Keyboard shortcuts

DMS has two input modes:

* **Normal mode** — nothing is focused; keyboard shortcuts are active.
* **Insert mode** — a form field has focus; shortcuts are disabled except
  **Escape**, which blurs the field and returns to normal mode (or closes an
  open dialog).

Navigation shortcuts start with **g** (like "go to…"): \`g d\` Documents,
\`g f\` Folders, \`g c\` Classes, \`g w\` Workflows, \`g a\` Administration
(admins only), \`g n\` Notifications, \`g h\` toggle this documentation.

Other defaults: \`n\` new document (Documents tab), \`/\` focus the search
box, \`?\` open the shortcuts dialog.

Every user can customize (or reset) any shortcut from the **?** dialog —
your choices are saved to your account and apply on every device.
`;

const DOCS_SECTIONS = [
  ['overview', 'Overview', DOC_OVERVIEW],
  ['documents', 'Documents & search', DOC_DOCUMENTS],
  ['folders', 'Folders', DOC_FOLDERS],
  ['classes', 'Document classes', DOC_CLASSES],
  ['workflows', 'Workflows', DOC_WORKFLOWS],
  ['admin', 'Administration', DOC_ADMIN],
  ['notifications', 'Notifications', DOC_NOTIFICATIONS],
  ['shortcuts', 'Keyboard shortcuts', DOC_SHORTCUTS],
];

async function viewDocs(main, section) {
  const cur = DOCS_SECTIONS.some(s => s[0] === section) ? section : 'overview';
  const nav_ = el('div', { class: 'docs-help-nav' }, DOCS_SECTIONS.map(([key, label]) =>
    el('a', {
      href: '#', class: 'docs-nav-link' + (key === cur ? ' active' : ''),
      onclick: (e) => { e.preventDefault(); nav('docs', key); }
    }, label)));
  const content = DOCS_SECTIONS.find(s => s[0] === cur)[2];
  main.append(el('div', { class: 'docs-layout' },
    el('div', { class: 'panel docs-sidebar' },
      el('div', { class: 'row', style: 'margin-bottom:8px' },
        el('h2', { class: 'grow' }, 'Documentation'),
        el('button', { class: 'btn secondary small', onclick: toggleDocs }, '← Back')),
      el('p', { class: 'muted', style: 'margin-bottom:8px' }, 'Shortcut: g h'),
      nav_),
    el('div', { class: 'panel docs-content' }, renderMarkdown(content))));
}
