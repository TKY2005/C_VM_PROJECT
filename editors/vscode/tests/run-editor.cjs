const { runTests } = require('@vscode/test-electron');
const { mkdtempSync, writeFileSync } = require('node:fs');
const { tmpdir } = require('node:os');
const path = require('node:path');

const root = mkdtempSync(path.join(tmpdir(), 'tkyc-editor-test-'));
writeFileSync(path.join(root, 'main.tkyc'), 'import "helper.tkyc";\nint32 main(){return helper();}\n');
writeFileSync(path.join(root, 'helper.tkyc'), 'int32 helper(){return 7;}\n');
writeFileSync(path.join(root, 'completion.tkyc'),
  'struct Timer{int32 ticks;float32 seconds;};\n' +
  'int32 add(int32 left,int32 right){return left+right;}\n' +
  'void edit(int32 parameter){Timer timer;int32 local=1;lo;timer.;add(local,);}\n');
runTests({
  ...(process.env.VSCODE_EXECUTABLE_PATH ? { vscodeExecutablePath: process.env.VSCODE_EXECUTABLE_PATH } : {}),
  extensionDevelopmentPath: path.resolve(__dirname, '..'),
  extensionTestsPath: path.resolve(__dirname, 'editor', 'index.cjs'),
  launchArgs: [root, '--disable-extensions', '--disable-workspace-trust', '--skip-welcome', '--skip-release-notes',
    '--disable-gpu', '--user-data-dir', path.join(root, 'user-data')],
}).then(() => console.log('VS Code integration checks passed.'), error => { console.error(error); process.exitCode = 1; });
