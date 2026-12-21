// Checks a Windows package folder (a build's Release folder, the portable
// folder, or an installed copy) without running anything in it.
//
//   node tests/package-check.cjs "<folder>" [--strict]
//
// It reads the import table of every .exe and .dll and fails when
//   - a binary imports a redistributable library (C++ runtime, Qt) that is not
//     in the folder, which would only work on a PC that happens to have it;
//   - the folder carries a redistributable library that nothing imports;
//   - a library the app no longer uses has come back (Qt Network and the
//     plugins that pull it in, unused image formats, the Windows style plugin).
// --strict also fails on test and benchmark programs, which do not ship.

const fs = require('fs');
const path = require('path');

const args = process.argv.slice(2);
const strict = args.includes('--strict');
const root = args.find((a) => !a.startsWith('--'));
if (!root || !fs.existsSync(root)) {
  console.error('usage: node tests/package-check.cjs "<package folder>" [--strict]');
  process.exit(2);
}

const UNWANTED = [
  /^qt6network\.dll$/i,
  /^concrt140\.dll$/i,
  /^msvcp140_atomic_wait\.dll$/i,
  /^msvcp140_codecvt_ids\.dll$/i,
  /^(generic|tls|networkinformation|styles|translations)[\\/]/i,
  /^imageformats[\\/]q(gif|ico|jpeg)\.dll$/i,
  /^cli[\\/]/i,
];
const NOT_SHIPPED = /^patch-ribbon-(unit|signal|benchmark|ui-test|cable-ring-test|parity)\.exe$/i;
// Libraries that must travel with the app. ucrtbase and the api-ms-* sets are
// part of Windows 10 and later, so they are not listed here.
const REDISTRIBUTABLE = /^(msvcp\d|vcruntime\d|concrt\d|vccorlib\d|vcomp\d|qt6)/i;

function walk(dir, base = '') {
  const out = [];
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const rel = base ? `${base}/${entry.name}` : entry.name;
    if (entry.isDirectory()) out.push(...walk(path.join(dir, entry.name), rel));
    else out.push(rel);
  }
  return out;
}

function imports(file) {
  const b = fs.readFileSync(file);
  if (b.length < 0x40 || b.readUInt16LE(0) !== 0x5a4d) return null;
  const pe = b.readUInt32LE(0x3c);
  if (pe + 24 > b.length || b.readUInt32LE(pe) !== 0x4550) return null;
  const sectionCount = b.readUInt16LE(pe + 6);
  const optionalSize = b.readUInt16LE(pe + 20);
  const optional = pe + 24;
  const magic = b.readUInt16LE(optional);
  const directories = optional + (magic === 0x20b ? 112 : 96);
  const sections = [];
  for (let i = 0; i < sectionCount; ++i) {
    const s = optional + optionalSize + i * 40;
    sections.push({
      virtualSize: b.readUInt32LE(s + 8),
      virtualAddress: b.readUInt32LE(s + 12),
      rawSize: b.readUInt32LE(s + 16),
      rawOffset: b.readUInt32LE(s + 20),
    });
  }
  const offset = (rva) => {
    for (const s of sections) {
      const size = Math.max(s.virtualSize, s.rawSize);
      if (rva >= s.virtualAddress && rva < s.virtualAddress + size) return rva - s.virtualAddress + s.rawOffset;
    }
    return -1;
  };
  const text = (rva) => {
    const at = offset(rva);
    if (at < 0) return '';
    let end = at;
    while (end < b.length && b[end] !== 0) ++end;
    return b.toString('latin1', at, end);
  };
  const names = [];
  const table = (index, entrySize, nameField) => {
    const rva = b.readUInt32LE(directories + index * 8);
    if (!rva) return;
    for (let at = offset(rva); at >= 0 && at + entrySize <= b.length; at += entrySize) {
      const nameRva = b.readUInt32LE(at + nameField);
      if (!nameRva) break;
      const name = text(nameRva);
      if (name) names.push(name.toLowerCase());
    }
  };
  table(1, 20, 12); // import directory
  table(13, 32, 4); // delay-load import directory
  return names;
}

const files = walk(root);
const inRoot = new Set(files.filter((f) => !f.includes('/')).map((f) => f.toLowerCase()));
const problems = [];
const used = new Set();
let binaries = 0;
let bytes = 0;

for (const rel of files) {
  bytes += fs.statSync(path.join(root, rel)).size;
  if (UNWANTED.some((re) => re.test(rel))) problems.push(`unwanted file: ${rel}`);
  if (strict && NOT_SHIPPED.test(path.basename(rel))) problems.push(`test program in a package: ${rel}`);
  if (!/\.(exe|dll)$/i.test(rel)) continue;
  const names = imports(path.join(root, rel));
  if (!names) {
    problems.push(`not a readable Windows binary: ${rel}`);
    continue;
  }
  ++binaries;
  const folder = path.dirname(rel) === '.' ? '' : `${path.dirname(rel)}/`;
  for (const name of names) {
    used.add(name);
    if (!REDISTRIBUTABLE.test(name)) continue;
    // Windows looks beside the program first. Plugins are loaded by the app,
    // so the app folder already holds everything they import.
    const beside = files.some((f) => f.toLowerCase() === `${folder}${name}`.toLowerCase());
    const pluginUsesAppFolder = /\.dll$/i.test(rel) && inRoot.has(name);
    if (!beside && !pluginUsesAppFolder) problems.push(`${rel} imports ${name}, which is not in the package`);
  }
}

for (const rel of files) {
  const name = path.basename(rel).toLowerCase();
  if (!/\.dll$/i.test(name) || !REDISTRIBUTABLE.test(name)) continue;
  if (!used.has(name)) problems.push(`nothing imports ${rel}`);
}

for (const required of ['patchribbon.exe', 'qt6core.dll', 'qt6gui.dll', 'qt6widgets.dll', 'qt6svg.dll']) {
  if (!inRoot.has(required)) problems.push(`missing ${required}`);
}
for (const plugin of ['platforms/qwindows.dll', 'imageformats/qsvg.dll', 'iconengines/qsvgicon.dll']) {
  if (!files.some((f) => f.toLowerCase() === plugin)) problems.push(`missing ${plugin}`);
}

console.log(`${files.length} files, ${binaries} binaries, ${(bytes / 1048576).toFixed(2)} MB in ${root}`);
if (problems.length) {
  for (const p of problems) console.log(`FAIL  ${p}`);
  process.exit(1);
}
console.log('PACKAGE CHECK PASSED');
