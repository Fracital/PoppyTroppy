import { copyFile, cp, mkdir, readdir, stat } from 'node:fs/promises';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { build } from 'esbuild';

const rootDir = dirname(fileURLToPath(import.meta.url));
const distDir = resolve(rootDir, 'dist');
const pagesSrcDir = resolve(rootDir, 'pages');
const pagesDistDir = resolve(distDir, 'pages');
const pmSrcDir = resolve(rootDir, 'pm');
const pmDistDir = resolve(distDir, 'pm');

async function listFilesRecursive(dir, prefix) {
  const entries = (await readdir(dir, { withFileTypes: true })).sort((a, b) =>
    a.name.localeCompare(b.name),
  );
  const files = [];
  for (const entry of entries) {
    const full = join(dir, entry.name);
    const rel = `${prefix}/${entry.name}`;
    if (entry.isDirectory()) {
      files.push(...(await listFilesRecursive(full, rel)));
    } else if (entry.isFile()) {
      const info = await stat(full);
      files.push({ rel, size: info.size });
    }
  }
  return files;
}

async function main() {
  await mkdir(distDir, { recursive: true });
  await mkdir(pagesDistDir, { recursive: true });
  await mkdir(pmDistDir, { recursive: true });

  const common = {
    bundle: true,
    format: 'iife',
    platform: 'browser',
    target: ['es2020'],
    minify: true,
    sourcemap: true,
    logLevel: 'info',
  };

  await Promise.all([
    build({
      ...common,
      entryPoints: [resolve(rootDir, 'src/loader.ts')],
      outfile: resolve(distDir, 'loader.js'),
    }),
    build({
      ...common,
      entryPoints: [resolve(rootDir, 'src/pop-shim.ts')],
      outfile: resolve(distDir, 'pop-shim.js'),
    }),
    copyFile(resolve(rootDir, 'index.html'), resolve(distDir, 'index.html')),
    copyFile(resolve(rootDir, 'src/shell.css'), resolve(distDir, 'shell.css')),
    copyFile(resolve(rootDir, 'pop-config.json'), resolve(distDir, 'pop-config.json')),
    cp(pagesSrcDir, pagesDistDir, { recursive: true }),
    cp(pmSrcDir, pmDistDir, { recursive: true }),
  ]);

  const outputs = ['loader.js', 'pop-shim.js', 'index.html', 'shell.css', 'pop-config.json'];
  for (const name of outputs) {
    const info = await stat(resolve(distDir, name));
    console.log(`dist/${name} (${info.size} bytes)`);
  }

  for (const item of await listFilesRecursive(pagesDistDir, 'dist/pages')) {
    console.log(`${item.rel} (${item.size} bytes)`);
  }

  for (const item of await listFilesRecursive(pmDistDir, 'dist/pm')) {
    console.log(`${item.rel} (${item.size} bytes)`);
  }
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
