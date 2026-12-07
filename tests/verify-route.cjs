const { spawn } = require('node:child_process');
const { mkdirSync, createWriteStream } = require('node:fs');
const path = require('node:path');
const { setTimeout: delay } = require('node:timers/promises');

const [donor, output, bin = 'build/Release', logDir = 'build/verification', mode = 'engine'] = process.argv.slice(2);
if (!donor || !output || donor.toLowerCase() === output.toLowerCase()) {
    console.error('Usage: node tests/verify-route.cjs "<original output ID>" "<test output ID>" [bin] [logDir] [engine|route|sum]');
    process.exit(2);
}

mkdirSync(logDir, { recursive: true });
const children = [];

function execute(name, program, args) {
    const child = spawn(path.resolve(bin, program + '.exe'), args, { windowsHide: true });
    children.push(child);
    const log = createWriteStream(path.join(logDir, name + '.txt'));
    let stdout = '';
    let stderr = '';
    child.stdout.setEncoding('utf8');
    child.stderr.setEncoding('utf8');
    child.stdout.on('data', (data) => { stdout += data; log.write(data); });
    child.stderr.on('data', (data) => { stderr += data; log.write(data); });
    const done = new Promise((resolve) => {
        child.on('error', (error) => { stderr += error.message; });
        child.on('close', (code) => {
            log.end();
            resolve({ stdout, stderr, code });
        });
    });
    return { child, done, name };
}

async function completed(run) {
    const result = await run.done;
    if (result.code !== 0) throw new Error(`${run.name} exit ${result.code}: ${result.stderr.trim()}`);
    return result.stdout;
}

function windows(log) {
    return log.split(/\r?\n/).filter((line) => line.startsWith('Window ')).map((line) => {
        const amplitudes = [...line.matchAll(/(?:L|R)=(\d+\.\d+)/g)].map((match) => Number(match[1]));
        if (amplitudes.length !== 8) throw new Error('Unexpected endpoint measurement format');
        return amplitudes;
    });
}

const minimum = 0.001;
const isolation = 0.032; // At least 30 dB suppression in the measured mix.

function correctlyMapped([left, leftOnRight, rightOnLeft, right]) {
    return left > minimum && right > minimum && leftOnRight < left * isolation && rightOnLeft < right * isolation;
}

function isolated(window) {
    return Math.max(...window.slice(4)) < Math.min(window[0], window[3]) * isolation;
}

async function verify() {
    const selected = execute('selected', 'patch-ribbon-signal', ['selected', donor, '20']);
    const decoy = execute('decoy', 'patch-ribbon-signal', ['decoy', donor, '20']);
    await delay(800);
    for (const player of [selected, decoy]) {
        if (!player.child.pid || player.child.exitCode !== null) await completed(player);
    }
    const apps = execute('apps', 'patch-ribbon', ['apps']);
    const sessions = await completed(apps);
    for (const player of [selected, decoy]) {
        if (!sessions.split(/\r?\n/).some((line) =>
            line.startsWith(player.child.pid + '\t') && line.endsWith('\tplaying'))) {
            throw new Error(`Did not enumerate playing ${player.name} PID ${player.child.pid}`);
        }
    }

    const donorProbe = execute('donor', 'patch-ribbon-signal', ['probe', donor, '9']);
    const routeArgs = mode === 'sum'
        ? ['sum', String(selected.child.pid), String(decoy.child.pid), output, '12']
        : [mode, String(selected.child.pid), output, '12'];
    const route = execute('route', 'patch-ribbon', routeArgs);
    await delay(2000);
    const outputProbe = execute('output', 'patch-ribbon-signal', ['probe', output, '7']);
    const donorWindows = windows(await completed(donorProbe));
    const routeLog = await completed(route);
    const outputWindows = windows(await completed(outputProbe));
    if (!routeLog.includes('Routing to ') && !routeLog.includes('Summing ')) {
        throw new Error('Route did not report start');
    }
    if (!routeLog.includes('Route stopped.') && !routeLog.includes('Sum stopped.')) {
        throw new Error('Route did not report stop');
    }
    if (donorWindows.length < 5 || !donorWindows.every((window) => correctlyMapped(window) &&
        window[4] > minimum && window[7] > minimum)) {
        throw new Error('Donor probe did not confirm all four tags throughout the overlapping measurement');
    }
    if (mode === 'sum') {
        const summedMapped = (w) => correctlyMapped(w) && correctlyMapped(w.slice(4));
        if (outputWindows.length < 5 || !outputWindows.every(summedMapped)) {
            throw new Error('Sum output probe did not verify all four summed tags and stereo separation in every window');
        }
        console.log(`PASS [sum] ${donorWindows.length} donor windows and ${outputWindows.length} destination windows`);
        console.log('Both sources summed onto destination with all 4 tags present and >=30 dB L/R channel separation.');
    } else {
        if (outputWindows.length < 5 || !outputWindows.every((window) => correctlyMapped(window) && isolated(window))) {
            throw new Error('Output probe did not verify stereo identity and app isolation in every measured window');
        }
        console.log(`PASS [${mode}] ${donorWindows.length} donor windows and ${outputWindows.length} destination windows`);
        console.log('Both selected channels mapped and opposite-channel and decoy tags suppressed by at least 30 dB.');
    }
}

verify().catch((error) => {
    console.error(error.message);
    process.exitCode = 1;
}).finally(() => {
    for (const child of children) {
        if (child.exitCode === null) child.kill();
    }
});
