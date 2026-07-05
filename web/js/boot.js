'use strict';

/* ---------------- boot ---------------- */

(async function boot() {
  if (token) {
    try { me = await api('GET', '/api/me'); } catch { token = null; me = null; }
  }
  if (me) loadShortcutOverrides();
  render();
  pollNotifs();
})();
