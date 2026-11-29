import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const cli = fileURLToPath(new URL('../node_modules/@vscode/vsce/vsce', import.meta.url));
const target = `${process.platform}-${process.arch}`;
const result = spawnSync(process.execPath, [cli, 'package', '--target', target,
  '--allow-missing-repository', '--skip-license', ...process.argv.slice(2)], { stdio: 'inherit', windowsHide: true });
if (result.error) throw result.error;
process.exitCode = result.status || 0;
