// Isolated Admin UI client for BLACK 0.6 Control Surface (never bundled into player web/ or F10).
const state = {
  challengeToken: '',
  csrfToken: '',
  accessToken: '',
  currentRevision: 1,
  currentEtag: '"rev-1"',
};

const out = document.querySelector('#output');
const badge = document.querySelector('#session-badge');
const apiBase = new URL('../api/v1/admin', import.meta.url).pathname;
const log = data => { out.textContent = typeof data === 'string' ? data : JSON.stringify(data, (key,value) => /token|password|secret/i.test(key) ? '[redacted]' : value, 2); };

async function api(path, { method = 'GET', body, headers = {} } = {}) {
  const h = { Accept: 'application/json', ...headers };
  if (body !== undefined) h['Content-Type'] = 'application/json';
  if (state.csrfToken && ['POST', 'PUT', 'PATCH', 'DELETE'].includes(method)) {
    h['X-CSRF-Token'] = state.csrfToken;
  }
  if (state.accessToken) {
    h.Authorization = `Bearer ${state.accessToken}`;
  }
  const res = await fetch(`${apiBase}${path}`, {
    method,
    headers: h,
    credentials: 'same-origin',
    body: body !== undefined ? JSON.stringify(body) : undefined,
  });
  const payload = await res.json().catch(() => ({}));
  return { status: res.status, headers: res.headers, payload };
}

document.querySelector('#login-form')?.addEventListener('submit', async e => {
  e.preventDefault();
  const handle = document.querySelector('#handle').value.trim();
  const password = document.querySelector('#password').value;
  const { status, payload } = await api('/auth/login', { method: 'POST', body: { handle, password } });
  log(payload);
  if (status === 200 && payload.mfa_challenge_token) {
    state.challengeToken = payload.mfa_challenge_token;
    document.querySelector('#mfa-form').hidden = false;
  }
});

document.querySelector('#mfa-form')?.addEventListener('submit', async e => {
  e.preventDefault();
  const totp_code = document.querySelector('#totp-code').value.trim();
  const { status, payload } = await api('/auth/mfa/verify', {
    method: 'POST',
    body: { mfa_challenge_token: state.challengeToken, totp_code },
  });
  log(payload);
  if (status === 200 && payload.admin_access_token) {
    state.accessToken = payload.admin_access_token;
    state.csrfToken = payload.csrf_token || '';
    badge.textContent = `AAL2 // ${payload.admin?.handle || 'ADMIN'}`;
    document.querySelector('#config-panel').hidden = false;
    document.querySelector('#moderation-panel').hidden = false;
  }
});

document.querySelector('#load-config')?.addEventListener('click', async () => {
  const serverId = document.querySelector('#server-id').value.trim();
  const { status, headers, payload } = await api(`/servers/${encodeURIComponent(serverId)}/config`);
  log(payload);
  if (status === 200) {
    state.currentRevision = payload.desired_revision;
    state.currentEtag = headers.get('ETag') || `"rev-${payload.desired_revision}"`;
    document.querySelector('#revision-bar').textContent =
      `Desired Rev: ${payload.desired_revision} | Effective Rev: ${payload.effective_revision} | ETag: ${state.currentEtag}`;
    const c = payload.desired_config || {};
    document.querySelector('#cfg-name').value = c.name || '';
    document.querySelector('#cfg-max-players').value = c.max_players ?? 7;
    document.querySelector('#cfg-frag-limit').value = c.frag_limit ?? 25;
    document.querySelector('#cfg-time-limit').value = c.time_limit_min ?? 15;
    document.querySelector('#cfg-grenades').value = c.grenades ?? 2;
    document.querySelector('#cfg-health-regen').checked = !!c.health_regeneration;
    document.querySelector('#cfg-maps').value = (c.maps || ['veblensk', 'cemetery']).join(',');
  }
});

document.querySelector('#config-form')?.addEventListener('submit', async e => {
  e.preventDefault();
  const serverId = document.querySelector('#server-id').value.trim();
  const config = {
    name: document.querySelector('#cfg-name').value.trim(),
    max_players: Number(document.querySelector('#cfg-max-players').value),
    frag_limit: Number(document.querySelector('#cfg-frag-limit').value),
    time_limit_min: Number(document.querySelector('#cfg-time-limit').value),
    grenades: Number(document.querySelector('#cfg-grenades').value),
    health_regeneration: document.querySelector('#cfg-health-regen').checked,
    maps: document.querySelector('#cfg-maps').value.split(',').map(s => s.trim()).filter(Boolean),
  };
  const body = {
    request_id: crypto.randomUUID(),
    expected_revision: state.currentRevision,
    config,
  };
  const { status, headers, payload } = await api(`/servers/${encodeURIComponent(serverId)}/config`, {
    method: 'PATCH',
    headers: { 'If-Match': state.currentEtag },
    body,
  });
  log(payload);
  if (status === 200 || status === 202) {
    state.currentRevision = payload.desired_revision;
    state.currentEtag = headers.get('ETag') || `"rev-${payload.desired_revision}"`;
    document.querySelector('#revision-bar').textContent =
      `Desired Rev: ${payload.desired_revision} | Effective Rev: ${payload.effective_revision} | ETag: ${state.currentEtag}`;
  }
});

document.querySelector('#mod-form')?.addEventListener('submit', async e => {
  e.preventDefault();
  const serverId = document.querySelector('#server-id').value.trim();
  const body = {
    request_id: crypto.randomUUID(),
    server_instance_id: document.querySelector('#mod-instance').value.trim(),
    connection_id: Number(document.querySelector('#mod-conn').value),
    slot: Number(document.querySelector('#mod-slot').value),
    action: document.querySelector('#mod-action').value,
    duration_seconds: Number(document.querySelector('#mod-duration').value),
    reason: document.querySelector('#mod-reason').value.trim(),
  };
  const { payload } = await api(`/servers/${encodeURIComponent(serverId)}/moderation`, {
    method: 'POST',
    body,
  });
  log(payload);
});
