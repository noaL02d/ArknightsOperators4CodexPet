// Layout I/O is the only privileged part of the editor. The native host
// publishes model files on the same virtual origin as the editor page.
const editorHost = (() => {
  const webview = window.chrome?.webview;
  if (!webview) {
    // Source preview with Electron. Packaged WebView2 builds never need Node.
    if (typeof require !== 'function') return null;
    const fs = require('node:fs/promises');
    const path = require('node:path');
    const { fileURLToPath } = require('node:url');
    const { ipcRenderer } = require('electron');
    const { catalog } = require('../operators.cjs');
    return {
      catalog: () => catalog(path.resolve(__dirname, '../..')),
      load: id => ipcRenderer.invoke('load-layout', id),
      save: (payload, exportCopy) =>
        ipcRenderer.invoke('save-layout', JSON.stringify(payload, null, 2), exportCopy),
      ready: error => ipcRenderer.send('preview-ready', error),
      read: url => fs.readFile(fileURLToPath(url.href)),
    };
  }

  const pending = new Map();
  let nextId = 1;
  webview.addEventListener('message', ({ data }) => {
    const request = pending.get(data?.id);
    if (!request) return;
    pending.delete(data.id);
    clearTimeout(request.timeout);
    if (data.error) request.reject(new Error(data.error));
    else request.resolve(data.result);
  });

  function invoke(method, fields = {}) {
    const id = nextId++;
    return new Promise((resolve, reject) => {
      const timeout = setTimeout(() => {
        pending.delete(id);
        reject(new Error('布局编辑器未响应，请重试。'));
      }, 10000);
      pending.set(id, { resolve, reject, timeout });
      try {
        webview.postMessage({ id, method, ...fields });
      } catch (error) {
        clearTimeout(timeout);
        pending.delete(id);
        reject(error);
      }
    });
  }

  return {
    catalog: () => invoke('catalog'),
    load: operatorId => invoke('load-layout', { operatorId }),
    save: (payload, exportCopy) => invoke('save-layout', {
      operatorId: payload.operatorId,
      text: JSON.stringify(payload, null, 2),
      exportCopy,
    }),
    ready: error => webview.postMessage({ id: nextId++, method: 'preview-ready', error }),
    async read(url) {
      const response = await fetch(url, { mode: 'same-origin', cache: 'no-store' });
      if (!response.ok) throw new Error('资源读取失败（' + response.status + '）' + url.pathname);
      return response.arrayBuffer();
    },
  };
})();
