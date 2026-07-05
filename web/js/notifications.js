'use strict';

/* ---------------- notifications polling ---------------- */

async function pollNotifs() {
  if (!me) return;
  try {
    const r = await api('GET', '/api/notifications');
    if (r.unread !== unread) {
      unread = r.unread;
      const btn = [...document.querySelectorAll('header .tab')]
        .find(b => b.textContent.startsWith('Notifications'));
      if (btn) {
        btn.querySelector('.badge')?.remove();
        if (unread) btn.append(el('span', { class: 'badge' }, String(unread)));
      }
    }
  } catch { /* ignore */ }
}
setInterval(pollNotifs, 15000);

/* ---------------- notifications ---------------- */

async function viewNotifications(main) {
  const r = await api('GET', '/api/notifications');
  const panel = el('div', { class: 'panel' },
    el('div', { class: 'row', style: 'margin-bottom:10px' },
      el('h2', { class: 'grow' }, 'Notifications'),
      r.items.length ? el('button', {
        class: 'btn secondary small',
        onclick: async () => { await api('POST', '/api/notifications/read'); unread = 0; nav('notifications'); }
      }, 'Mark all as read') : null),
    r.items.length
      ? r.items.map(n => el('div', { class: 'notif' + (n.read ? '' : ' unread') },
          el('div', {},
            n.document_id
              ? el('a', { href: '#', onclick: (e) => { e.preventDefault(); nav('doc', n.document_id); } }, n.message)
              : n.message),
          el('div', { class: 'when' }, n.created_at)))
      : el('p', { class: 'muted' },
          'No notifications. Subscribe to a document class under "Classes" to get notified about new documents, versions and workflow activity.'));
  main.append(panel);
}
