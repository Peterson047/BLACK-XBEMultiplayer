// Diagnostics stay on the same loopback server. Never serialize ISO/audio data.
export const logSession = crypto.randomUUID();
let queue = [], sending = false, failures = 0, dropped = 0;
// Only the loopback dev server (web/serve.py) accepts diagnostics; deployed pages never post them.
let enabled = ['localhost', '127.0.0.1', '[::1]'].includes(location.hostname);
export function recordDiagnostic(type, details) {
  if (!enabled) return;
  if (new TextEncoder().encode(JSON.stringify(details)).byteLength > 24000) details = {truncated: true, text: JSON.stringify(details).slice(0, 4000)};
  if (queue.length >= 512) { queue.shift(); dropped++; }
  queue.push({time: new Date().toISOString(), ms: Math.round(performance.now()), type, details});
}
async function flush() {
  if (sending || !queue.length) return;
  sending = true;
  const records = [];
  let bytes = 0;
  while (queue.length && records.length < 100) {
    const size = new TextEncoder().encode(JSON.stringify(queue[0])).byteLength;
    if (bytes + size > 48000) break;
    bytes += size; records.push(queue.shift());
  }
  try {
    const response = await fetch('./__black_log', {
      method: 'POST', headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({session: logSession, records}), keepalive: true,
    });
    // Only web/serve.py accepts diagnostics; a deployed server answers 403/404/405.
    if ([403, 404, 405].includes(response.status)) { enabled = false; queue = []; return; }
    if (!response.ok) throw new Error(`HTTP ${response.status}`);
    failures = 0;
    if (dropped) { const count = dropped; dropped = 0; recordDiagnostic('log-overflow', {dropped: count}); }
  } catch (error) {
    queue = records.concat(queue).slice(-512);
    if (!failures++) console.warn('Captura local de logs indisponível:', error.message);
  } finally { sending = false; }
}
if (enabled) setInterval(flush, 500);
window.addEventListener('pagehide', () => { void flush(); });
window.addEventListener('error', event => recordDiagnostic('page-error', {
  message: String(event.message).slice(0, 16000), stack: String(event.error?.stack || '').slice(0, 16000),
}));
window.addEventListener('unhandledrejection', event => recordDiagnostic('page-rejection', {
  message: String(event.reason?.stack || event.reason).slice(0, 16000),
}));
recordDiagnostic('session', {userAgent: navigator.userAgent, url: location.href});
