const { app, BrowserWindow, ipcMain } = require('electron');
const fs = require('node:fs');
const path = require('node:path');

const root = path.resolve(__dirname, '../..');

app.whenReady().then(async () => {
  const win = new BrowserWindow({
    width: 1280,
    height: 820,
    minWidth: 960,
    minHeight: 640,
    backgroundColor: '#0f1116',
    title: 'Arknights Pet · 布局编辑器',
    webPreferences: { nodeIntegration: true, contextIsolation: false },
  });
  win.removeMenu();

  ipcMain.handle('save-layout', async (_event, text) => {
    const targets = [
      path.join(root, 'layout.json'),
      path.join(app.getPath('appData'), 'ArknightsOperators4CodexPet', 'layout.json'),
    ];
    for (const target of targets) {
      fs.mkdirSync(path.dirname(target), { recursive: true });
      fs.writeFileSync(target, text, 'utf8');
    }
    return targets;
  });

  await win.loadFile(path.join(__dirname, 'index.html'));
});

app.on('window-all-closed', () => app.quit());
