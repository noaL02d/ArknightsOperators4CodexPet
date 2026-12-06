const { app, BrowserWindow, ipcMain } = require('electron');
const fs = require('node:fs');
const path = require('node:path');

const root = path.resolve(__dirname, '../..');

function layoutPaths() {
  const appData = process.env.APPDATA || app.getPath('appData');
  return [
    path.join(app.isPackaged ? path.dirname(process.execPath) : root, 'layout.json'),
    path.join(appData, 'ArknightsOperators4CodexPet', 'layout.json'),
  ];
}

function writeLayout(target, text) {
  fs.mkdirSync(path.dirname(target), { recursive: true });
  const temporary = target + '.' + process.pid + '.tmp';
  try {
    fs.writeFileSync(temporary, text, 'utf8');
    fs.renameSync(temporary, target);
  } finally {
    fs.rmSync(temporary, { force: true });
  }
}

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

  ipcMain.handle('load-layout', () => {
    const [exportPath, userPath] = layoutPaths();
    const candidates = [userPath];
    if (!app.isPackaged) candidates.push(path.join(root, 'native', 'build', 'layout.json'));
    candidates.push(exportPath);
    for (const target of candidates) {
      try {
        return JSON.parse(fs.readFileSync(target, 'utf8'));
      } catch (error) {
        if (error.code !== 'ENOENT') throw error;
      }
    }
    return {};
  });

  ipcMain.handle('save-layout', (_event, text, exportCopy) => {
    const [exportPath, userPath] = layoutPaths();
    writeLayout(userPath, text);
    if (exportCopy) writeLayout(exportPath, text);
    return exportCopy ? exportPath : userPath;
  });

  await win.loadFile(path.join(__dirname, 'index.html'));
});

app.on('window-all-closed', () => app.quit());
