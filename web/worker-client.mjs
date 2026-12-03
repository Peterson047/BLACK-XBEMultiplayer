// Independent validation worker; later this boundary will host the game loop.
export function inspectInWorker(file, signal) {
  return new Promise((resolve, reject) => {
    const worker = new Worker(new URL('./runtime-worker.mjs', import.meta.url), { type: 'module' });
    const timer = setTimeout(() => finish(new Error('O worker não concluiu a leitura em 60 segundos.')), 60000);
    const abort = () => finish(new DOMException('Seleção substituída.', 'AbortError'));
    function finish(error, value) {
      clearTimeout(timer);
      signal?.removeEventListener('abort', abort);
      worker.terminate();
      error ? reject(error) : resolve(value);
    }
    if (signal?.aborted) { abort(); return; }
    signal?.addEventListener('abort', abort, { once: true });
    worker.onerror = event => finish(new Error(event.message || 'Falha no worker Wasm.'));
    worker.onmessage = ({ data }) => {
      if (data.type === 'disc-ready') finish(null, data);
      else if (data.type === 'disc-error') finish(new Error(data.message));
    };
    worker.postMessage({ type: 'inspect-disc', file });
  });
}
