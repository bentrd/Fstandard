import { spawn } from 'node:child_process';
import { constants, cpSync, existsSync, mkdtempSync, realpathSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';

const site = realpathSync(fileURLToPath(new URL('../', import.meta.url)));
const args = process.argv.slice(2);
// Vite's worker resolver treats # as a fragment even in a local path.
const staged = /[#?]/.test(site) ? mkdtempSync(join(tmpdir(), 'framez-site-')) : null;
const cwd = staged ?? site;

try {
  if (staged) {
    const files = ['index.html', 'package.json', 'vite.config.js', 'src', 'public', 'node_modules'];
    if (args[0] === 'preview') files.push('dist');
    for (const name of files) {
      const source = join(site, name);
      if (existsSync(source)) {
        cpSync(source, join(staged, name), {
          recursive: true, mode: constants.COPYFILE_FICLONE, verbatimSymlinks: true,
        });
      }
    }
    if (args[0] === 'dev') console.error('Using a temporary copy for this path. Restart Vite to pick up source edits.');
  }

  const child = spawn(process.execPath, [join(cwd, 'node_modules/vite/bin/vite.js'), ...args], {
    cwd, stdio: 'inherit', env: { ...process.env, FSTANDARD_SITE_SOURCE: site },
  });
  for (const signal of ['SIGINT', 'SIGTERM']) process.once(signal, () => child.kill(signal));
  const code = await new Promise((resolve, reject) => {
    child.once('error', reject);
    child.once('exit', (status) => resolve(status ?? 1));
  });
  if (staged && code === 0 && args[0] === 'build') {
    rmSync(join(site, 'dist'), { recursive: true, force: true });
    cpSync(join(staged, 'dist'), join(site, 'dist'), { recursive: true, mode: constants.COPYFILE_FICLONE });
  }
  process.exitCode = code;
} finally {
  if (staged) rmSync(staged, { recursive: true, force: true });
}
