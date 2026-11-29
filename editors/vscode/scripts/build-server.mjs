import { spawnSync } from 'node:child_process';
import { copyFileSync, existsSync, mkdirSync, chmodSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const extension = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const root = resolve(extension, '../..');
const windows = process.platform === 'win32';
const make = process.env.TKYC_MAKE || (windows && existsSync('C:/msys64/ucrt64/bin/mingw32-make.exe')
  ? 'C:/msys64/ucrt64/bin/mingw32-make.exe' : windows ? 'mingw32-make' : 'make');
const env = { ...process.env };
// The documented Windows toolchain keeps g++ alongside make.
if (windows) env.Path = `${dirname(make)};${process.env.Path || process.env.PATH || ''}`;
const result = spawnSync(make, ['build_lsp'], { cwd: root, env, stdio: 'inherit', windowsHide: true });
if (result.error) throw result.error;
if (result.status !== 0) process.exit(result.status || 1);
const name = windows ? 'tkyc-lsp.exe' : 'tkyc-lsp';
const destination = resolve(extension, 'server', name);
mkdirSync(dirname(destination), { recursive: true });
copyFileSync(resolve(root, 'bin', windows ? 'windows' : 'linux', 'release', name), destination);
copyFileSync(resolve(root, 'compiler/lsp/vendor/LICENSE.nlohmann'), resolve(extension, 'server/LICENSE.nlohmann'));
if (!windows) chmodSync(destination, 0o755);
console.log(`Bundled ${destination}`);
