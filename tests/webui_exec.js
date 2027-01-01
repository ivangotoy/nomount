// Checks that every value interpolated into a shell command in module/webroot/index.js is a
// constant, shellQuote()d or shellNum()-checked, and that addExclusion/removeExclusion never
// hand a non-numeric uid to the shell.  usage: node tests/webui_exec.js <index.js>
'use strict';
const fs = require('fs');
const src = fs.readFileSync(process.argv[2], 'utf8');
let failures = 0;
const fail = (msg) => { failures++; console.log('FAIL ' + msg); };

// ${} expressions on every line that builds a shell command
function exprs(line) {
    const out = [];
    for (let i = line.indexOf('${'); i >= 0; i = line.indexOf('${', i)) {
        let depth = 1, j = i + 2;
        while (j < line.length && depth) { if (line[j] === '{') depth++; else if (line[j] === '}') depth--; j++; }
        out.push(line.slice(i + 2, j - 1).trim());
        i = j;
    }
    return out;
}

const CONST = /^(NM_BIN|MOD_DIR|NM_DATA|NM_STATE_SEP|FILES\.\w+|filter)$/;
// the whole expression is one shellQuote()/shellNum() call (one level of inner parentheses), not one followed by more
const SAFE = /^(shellQuote|shellNum)\((?:[^()]|\([^()]*\))*\)$|^(?:\w+|\[\.\.\.(?:\w+|new Set\(\w+\))\])\.map\(shell(?:Num|Quote)\)\.join\(' '\)$|^ruleAddCmd\(r\)$/;
// ruleAddCmd/ruleDelCmd join arguments they quoted one by one: run below with hostile paths
const RULE_CMD = /^\s*return `\$\{NM_BIN\} rule (add|del) \$\{a\.join\(' '\)\}`;$/;
let shellLiterals = 0, inShell = false;
src.split('\n').forEach((line, n) => {
    // a command literal that goes on over more lines: those lines are checked as well
    const wasInShell = inShell;
    if (wasInShell || /exec\(`/.test(line)) inShell = (line.split('`').length - 1) % 2 ? !wasInShell : wasInShell;
    if (/^\s*const filter = /.test(line)) {
        for (const e of exprs(line)) if (!SAFE.test(e)) fail(`unquoted value in the module list filter: \${${e}} at line ${n + 1}`);
        return;
    }
    if (!wasInShell && !/exec\(|\$\{(NM_BIN|MOD_DIR|NM_DATA|FILES\.)/.test(line)) return;
    if (/^\s*const (NM_BIN|MOD_DIR|NM_DATA|FILES) =/.test(line)) return;
    if (/^\s*const (modPath|skipFile|disableFile) = `/.test(line)) return; // paths, shellQuote()d where used
    shellLiterals++;
    if (RULE_CMD.test(line)) return;
    for (const e of exprs(line)) {
        if (CONST.test(e) || SAFE.test(e) || /^isChecked \? 'on' : 'off'$/.test(e)) continue;
        fail(`unquoted shell interpolation \${${e}} at line ${n + 1}`);
    }
});
if (shellLiterals < 20) fail(`only ${shellLiterals} shell command literals found`);

// run addExclusion/removeExclusion with stubs
function extract(name) {
    const m = src.match(new RegExp(`(?:async )?function ${name}\\(`));
    if (!m) return null;
    let i = src.indexOf('{', m.index), depth = 0;
    for (; i < src.length; i++) { if (src[i] === '{') depth++; else if (src[i] === '}' && --depth === 0) break; }
    return src.slice(m.index, i + 1);
}
const pick = (re) => { const m = src.match(re); return m ? m[0] : ''; };
// what the page keeps about the picker, for code that is run without the page: a list that is there, nothing loading, nothing marked
const STATE = 'let allAppsCache = [{}], appLoadingPromise = null, isMultiSelectMode = false, selectedAppsMap = new Map(), exclusionsLoadId = 0;\n';
// code with the functions of the page it uses besides those in it and those the caller stands in for (given); a helper
// may be a function or a const that holds an arrow function, a pattern, a text or a number
function withHelpers(code, given) {
    const helpers = new Map([...src.matchAll(/^(?:async )?function (\w+)\(/gm)].map((m) => [m[1], () => extract(m[1])]));
    for (const m of src.matchAll(/^const (\w+) = (?:(?:async )?(?:\([^)\n]*\)|\w+) =>|[/'"\d])(?:.*;[ \t]*$|[^]*?\n\};?$)/gm)) helpers.set(m[1], () => m[0]);
    for (let more = true; more;) {
        more = false;
        for (const [n, text] of helpers) if (!given.includes(n) && new RegExp(`\\b${n}\\b`).test(code) && !new RegExp(`(?:function|const) ${n}\\b`).test(code)) { code += '\n' + text(); more = true; }
    }
    return code;
}
const cmds = [];
const code = [pick(/const shellQuote = .*\n/), pick(/const shellNum = .*\n/), pick(/const uidKey = .*\n/), pick(/const canonicalUid = .*\n/),
    extract('withExclusionList') || '', extract('addExclusion'), extract('removeExclusion')].join('\n');
const given = ['exec', 'readExclusionsJson', 'writeExclusionsJson', 'showToast', 'translate', 'loadExclusions', 'renderEmptyState', 'document', 'NM_BIN'];
const run = new Function(...given, STATE + withHelpers(code, given) + '\nreturn { addExclusion, removeExclusion,' +
    ' withExclusionList: typeof withExclusionList === "function" ? withExclusionList : (fn) => fn() };');
const api = run(async (c) => { cmds.push(c); return { errno: 0, stdout: '', stderr: '' }; }, async () => [], async () => ({ errno: 0 }),
    () => {}, (k) => k, async () => {}, () => {}, { getElementById: () => ({ children: [] }) }, '/nm');
(async () => {
    const bad = '10123; touch /pwned';
    await api.addExclusion(bad, 'x', 'p');
    await api.removeExclusion(bad, 'x', { remove() {}, style: {} });
    for (const c of cmds) if (c.includes('pwned')) fail(`shell command built from a non-numeric uid: ${c}`);
    cmds.length = 0;
    const rules = new Function('NM_BIN', [pick(/const shellQuote = .*\n/), extract('ruleUidArgs'), extract('ruleAddCmd'), extract('ruleDelCmd'),
        'return { ruleAddCmd, ruleDelCmd };'].join('\n'))('printf "%s\\n"');
    const hostile = { virtual: "/v'; echo pwned; '$(echo pwned)", real: '/r `echo pwned` "x"', uid: 10123, uid_end: 10123, opaque: true };
    for (const [cmd, want] of [[rules.ruleAddCmd(hostile), ['rule', 'add', '--opaque', '--uid', '10123', hostile.virtual, hostile.real]],
        [rules.ruleDelCmd(hostile), ['rule', 'del', '--uid', '10123', hostile.virtual]]]) {
        const got = require('child_process').spawnSync('sh', ['-c', cmd], { encoding: 'utf8' }).stdout;
        if (got !== want.join('\n') + '\n') fail(`rule command arguments: ${JSON.stringify(got)}`);
    }
    // a name with line breaks, made by an app in a folder that a module links to: taken out and put back it is that one rule
    const broken = { virtual: "/etc/a\n\n/system/bin/x -> /data/y (whiteout)\n", real: '/data/a\n\nb\n', uid: undefined };
    for (const [cmd, want] of [[rules.ruleAddCmd(broken), ['rule', 'add', broken.virtual, broken.real]], [rules.ruleDelCmd(broken), ['rule', 'del', broken.virtual]]]) {
        const got = require('child_process').spawnSync('sh', ['-c', cmd.replace('printf "%s\\n"', 'printf "%s\\0"')], { encoding: 'utf8' }).stdout;
        if (got !== want.join('\0') + '\0') fail(`rule command for a name with line breaks: ${JSON.stringify(got)}`);
    }
    await api.addExclusion('10123', 'x', 'p');
    if (!cmds.includes('/nm uid add 10123')) fail(`numeric uid not passed through: ${JSON.stringify(cmds)}`);

    // the exclusion and theme writers run in sh against a data dir in $TMPDIR, with a base64 that writes
    // half a file and fails (full /data): the command fails and leaves no temp file behind
    const os = require('os'), path = require('path'), { spawnSync } = require('child_process');
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'nm-webui-'));
    try {
        const bin = path.join(tmp, 'bin'), data = path.join(tmp, 'data');
        fs.mkdirSync(bin);
        fs.writeFileSync(path.join(bin, 'base64'), '#!/bin/sh\nprintf half\nexit 1\n', { mode: 0o755 });
        const writers = new Function('exec', 'activeTheme', 'isMaterial', 'customColor', 'useExpressivePalette', '_nmSeed', 'nmThemeDirty', 'showToast', 'translate',
            withHelpers([pick(/const NM_DATA = .*\n/), pick(/const FILES = .*\n/), pick(/const shellQuote = .*\n/),
             extract('writeExclusionsJson'), extract('syncThemeToDisk')].join('\n'), ['showToast', 'translate', 'exec']) + '\nreturn { writeExclusionsJson, syncThemeToDisk };');
        const written = [];
        const w = writers(async (c) => { written.push(c); return { errno: 0 }; }, 'dark', true, '#000000', true, null, false, () => {}, (k) => k);
        await w.writeExclusionsJson([{ uid: '10123' }]);
        await w.syncThemeToDisk();
        if (written.length !== 2) fail(`writers built ${written.length} commands`);
        for (const c of written) {
            const local = c.split('/data/adb/nomount').join(data);
            fs.rmSync(data, { recursive: true, force: true });
            const r = spawnSync('sh', ['-c', local], { env: { ...process.env, PATH: `${bin}:${process.env.PATH}` } });
            const left = fs.existsSync(data) ? fs.readdirSync(data) : [];
            if (r.status === 0 || left.length) fail(`failed write: exit ${r.status}, left ${JSON.stringify(left)}: ${c.slice(0, 60)}`);
            // and with the real base64 the same command writes the file
            fs.rmSync(data, { recursive: true, force: true });
            const ok = spawnSync('sh', ['-c', local]);
            const files = fs.existsSync(data) ? fs.readdirSync(data) : [];
            let parsed = false;
            try { parsed = files.length === 1 && !files[0].endsWith('.tmp') && !!JSON.parse(fs.readFileSync(path.join(data, files[0]), 'utf8')); } catch (e) {}
            if (ok.status !== 0 || !parsed) fail(`write: exit ${ok.status}, files ${JSON.stringify(files)} ${ok.stderr}: ${c.slice(0, 60)}`);
        }
    } finally { fs.rmSync(tmp, { recursive: true, force: true }); }

    // every key the WebUI translates is in the source locale, and a key the active locale lacks
    // falls back to the source locale instead of showing the raw key
    const en = JSON.parse(fs.readFileSync(path.join(path.dirname(process.argv[2]), 'locales', 'en.json'), 'utf8'));
    for (const m of src.matchAll(/translate\('([A-Za-z0-9_]+)'/g)) if (!(m[1] in en)) fail(`translate('${m[1]}'): key missing from locales/en.json`);
    const tStart = src.indexOf('const TPL_RE = '), tEnd = src.indexOf('\n};\n', tStart);
    const mk = new Function('translations', 'translationsCache', 'formatNumber', src.slice(tStart, tEnd + 3) + '\nreturn translate;');
    const tr = mk({ only_here: 'H' }, { en: { only_en: 'E', only_here: 'h' } }, String);
    if (tr('only_en') !== 'E' || tr('only_here') !== 'H' || tr('nowhere') !== 'nowhere')
        fail(`translate fallback: only_en=${tr('only_en')} only_here=${tr('only_here')} nowhere=${tr('nowhere')}`);

    // a state write whose result is dropped shows a change that was not made: every exec() and
    // writeExclusionsJson() statement uses its result (allowed: a .then() chain and a Promise.all() member)
    const lines = src.split('\n');
    lines.forEach((line, n) => {
        if (!/(^|[{;]|=>)\s*(await\s+)?(exec|writeExclusionsJson)\(/.test(line)) return;
        if (line.includes('.then(') || (n && lines[n - 1].includes('Promise.all('))) return;
        fail(`result of a state write dropped at line ${n + 1}: ${line.trim().slice(0, 80)}`);
    });
    // removeExclusion: a failed write of the exclusion list is reported and the entry stays
    const toasts = [];
    let removed = false;
    const apiFail = run(async () => ({ errno: 0, stdout: '', stderr: '' }), async () => [{ uid: '10123' }], async () => ({ errno: 1, stderr: 'full' }),
        (t) => toasts.push(t), (k) => k, async () => {}, () => {}, { getElementById: () => ({ children: [] }) }, '/nm');
    await apiFail.removeExclusion('10123', 'x', { remove() { removed = true; }, style: {} });
    if (removed || !toasts.includes('error_unblocking')) fail(`removeExclusion with a failed write: removed=${removed} toasts=${toasts}`);

    // readExclusionsJson: a missing list is [], a failed read or an unparsable list is an error (its callers
    // write the list back, so [] there would wipe every saved exclusion)
    const reader = (r) => new Function('exec', 'FILES', 'parseExclusionsJson',
        extract('readExclusionsJson') + '\nreturn readExclusionsJson;')(async () => r, { exclusions: '/x' }, (t) => JSON.parse(t));
    const outcome = async (r) => { try { return JSON.stringify(await reader(r)()); } catch (e) { return 'error'; } };
    for (const [name, r, want] of [['missing list', { errno: 0, stdout: '[]\n' }, '[]'],
                                   ['saved list', { errno: 0, stdout: '[{"uid":"10123"}]' }, '[{"uid":"10123"}]'],
                                   ['failed read', { errno: 1, stdout: '' }, 'error'],
                                   ['unparsable list', { errno: 0, stdout: '[{"uid":' }, 'error']]) {
        const got = await outcome(r);
        if (got !== want) fail(`readExclusionsJson ${name}: ${got}, want ${want}`);
    }

    // the safe-mode, dump-rules and isolated switches: a failed write is reported and the switch goes back
    {
        const els = {}, toastsOpt = [];
        const sw = () => ({ checked: false, onchange: null, closest: () => null, style: {} });
        for (const id of ['setting-safemode', 'setting-dumprule', 'setting-isolated']) els[`#${id} input`] = sw();
        const doc = {
            querySelector: (q) => els[q] || null,
            getElementById: (id) => (id === 'setting-isolated-card' ? { dataset: {}, style: {} } : null),
        };
        const init = new Function('document', 'exec', 'showToast', 'translate', 'renderThemePicker', 'FILES', 'NM_BIN', 'MOD_DIR',
            'setDumpNowVisible', 'writeExclusionsJson', 'loadModules', 'loadExclusions',
            'let optionsInitialized;\n' + extract('initOptionsUI') + '\nreturn initOptionsUI;')(
            doc, async () => ({ errno: 1, stdout: '', stderr: 'no space' }), (t) => toastsOpt.push(t), (k) => k, () => {},
            { disable: '/d', dump_rules: '/r', isolated: '/i' }, '/nm', '/m', () => {}, async () => ({ errno: 0 }), () => {}, () => {});
        init();
        for (const q of Object.keys(els)) {
            const input = els[q];
            if (typeof input.onchange !== 'function') { fail(`${q}: no change handler`); continue; }
            input.checked = true;
            await input.onchange({ target: input });
            if (input.checked !== false) fail(`${q}: failed write left the switch on`);
        }
        if (toastsOpt.filter((t) => t === 'save_failed').length !== 3) fail(`switch failures reported: ${JSON.stringify(toastsOpt)}`);
    }

    // isolated switch turned off while nm fails (no driver): the boot marker goes anyway (boot would turn it on
    // again), the failure is reported, the switch stays off
    {
        const input = { checked: false, onchange: null, closest: () => null, style: {} }, toastsIso = [], cmdsIso = [];
        const els = { '#setting-isolated input': input };
        const doc = { querySelector: (q) => els[q] || null, getElementById: (id) => (id === 'setting-isolated-card' ? { dataset: {}, style: {} } : null) };
        new Function('document', 'exec', 'showToast', 'translate', 'renderThemePicker', 'FILES', 'NM_BIN', 'MOD_DIR',
            'setDumpNowVisible', 'writeExclusionsJson', 'loadModules', 'loadExclusions',
            'let optionsInitialized;\n' + extract('initOptionsUI') + '\nreturn initOptionsUI;')(
            doc, async (c) => { cmdsIso.push(c); return { errno: c.startsWith('/nm ') ? 1 : 0, stdout: '', stderr: '' }; },
            (t) => toastsIso.push(t), (k) => k, () => {}, { disable: '/d', dump_rules: '/r', isolated: '/i' }, '/nm', '/m',
            () => {}, async () => ({ errno: 0 }), () => {}, () => {})();
        input.checked = false;
        await input.onchange({ target: input });
        if (!cmdsIso.includes('rm -f /i') || input.checked !== false || !toastsIso.includes('save_failed'))
            fail(`isolated off with a failing nm: cmds=${JSON.stringify(cmdsIso)} checked=${input.checked} toasts=${toastsIso}`);
    }

    // isolated switch flipped back while its change still runs: the second flip is refused and the switch shows the
    // change in progress (two runs at once could leave the kernel off and the boot marker on)
    {
        const input = { checked: false, onchange: null, closest: () => null, style: {} }, cmdsB = [];
        const card = { dataset: {}, style: {} };
        let release;
        const gate = new Promise((r) => { release = r; });
        new Function('document', 'exec', 'showToast', 'translate', 'renderThemePicker', 'FILES', 'NM_BIN', 'MOD_DIR',
            'setDumpNowVisible', 'writeExclusionsJson', 'loadModules', 'loadExclusions',
            'let optionsInitialized;\n' + extract('initOptionsUI') + '\nreturn initOptionsUI;')(
            { querySelector: (q) => (q === '#setting-isolated input' ? input : null), getElementById: (id) => (id === 'setting-isolated-card' ? card : null) },
            async (c) => { cmdsB.push(c); if (cmdsB.length === 1) await gate; return { errno: 0, stdout: '', stderr: '' }; },
            () => {}, (k) => k, () => {}, { disable: '/d', dump_rules: '/r', isolated: '/i' }, '/nm', '/m', () => {},
            async () => ({ errno: 0 }), () => {}, () => {})();
        input.checked = true;
        const first = input.onchange({ target: input });
        input.checked = false;
        const second = input.onchange({ target: input });
        release();
        await Promise.all([first, second]);
        if (JSON.stringify(cmdsB) !== JSON.stringify(['/nm uid block_isolated on', 'touch /i']) || input.checked !== true || card.dataset.busy)
            fail(`isolated switch flipped while busy: cmds=${JSON.stringify(cmdsB)} checked=${input.checked} busy=${card.dataset.busy}`);
    }

    // module switch: off writes the disable marker before the unload (a failed write unloads nothing, a failed
    // unload takes the marker back); on removes it before the load (a failed load puts it back). The switch then
    // shows what the next boot does: back where it was, unless the marker could not be taken back
    for (const [name, turnOn, failOn, want, wantChecked] of [
        ['off, failed marker write', false, ['touch'], ['touch'], true],
        ['off, failed unload', false, ['unload'], ['touch', 'unload', 'rm'], true],
        ['off, failed unload and marker kept', false, ['unload', 'rm'], ['touch', 'unload', 'rm'], false],
        ['on, failed load', true, ['load'], ['rm', 'load', 'touch'], false],
        ['on, failed load and marker not put back', true, ['load', 'touch'], ['rm', 'load', 'touch'], true]]) {
        const listeners = {}, steps = [], toastsMod = [];
        const node = (id) => ({ addEventListener: (type, fn) => { listeners[`${id}:${type}`] = (listeners[`${id}:${type}`] || []).concat(fn); } });
        const doc = { getElementById: node, querySelectorAll: () => [] };
        new Function('document', 'window', 'exec', 'shellQuote', 'MOD_DIR', 'FILES', 'showToast', 'loadModule', 'unloadModule', 'attachPullToRefresh', 'openAppSelector',
            extract('initDelegationAndAttach') + '\nreturn initDelegationAndAttach;')(
            doc, {}, async (c) => { const k = c.split(' ')[0]; steps.push(k); return { errno: failOn.includes(k) ? 1 : 0, stdout: '', stderr: k }; },
            (v) => `'${v}'`, '/m', { disable: '/d' }, (t) => toastsMod.push(t),
            async () => { steps.push('load'); if (failOn.includes('load')) throw new Error('load failed'); },
            async () => { steps.push('unload'); if (failOn.includes('unload')) throw new Error('unload failed'); }, () => {}, () => {})();
        const handler = (listeners['modules-list:change'] || [])[0];
        if (!handler) { fail('module switch handler not found'); break; }
        const label = { dataset: {}, classList: { add() {}, remove() {} } };
        const toggle = { checked: turnOn, closest: (sel) => (sel === '.custom-switch' ? label : sel === '.module-card' ? { dataset: { moduleId: 'x' } } : null) };
        await handler({ target: { closest: () => toggle }, preventDefault() {} });
        if (JSON.stringify(steps) !== JSON.stringify(want) || toggle.checked !== wantChecked || !toastsMod.length)
            fail(`module ${name}: steps=${JSON.stringify(steps)} checked=${toggle.checked} toasts=${toastsMod}`);
    }

    // a uid nm refuses (above 4294967295) is never saved: service.sh re-applies the saved list in one nm call, which
    // one such entry fails as a whole; a uid with leading zeros is saved as the number the kernel lists, and an entry
    // saved with them is still removed by that number
    {
        let list = [];
        const apiU = run(async () => ({ errno: 0, stdout: '', stderr: '' }), async () => list.slice(),
            async (d) => { list = d; return { errno: 0 }; }, () => {}, (k) => k, async () => {}, () => {},
            { getElementById: () => ({ children: [1] }) }, '/nm');
        await apiU.addExclusion('4294967296', 'x', 'p');
        if (list.length) fail(`uid above 4294967295 saved: ${JSON.stringify(list)}`);
        await apiU.addExclusion('010123', 'x', 'p');
        if (JSON.stringify(list.map((a) => a.uid)) !== '["10123"]') fail(`uid 010123 saved as ${JSON.stringify(list)}`);
        list = [{ uid: '010124' }];
        await apiU.removeExclusion('10124', 'x', { remove() {}, style: {} });
        if (list.length) fail(`entry saved as 010124 not removed by uid 10124: ${JSON.stringify(list)}`);
    }

    // two exclusion changes at once (two quick deletes, a delete during an add) both reach the saved list, and a
    // failed one does not stop the next
    {
        let list = [{ uid: '10123' }, { uid: '10456' }], failRead = false;
        const tick = () => new Promise((r) => setTimeout(r, 5));
        const apiQ = run(async () => ({ errno: 0, stdout: '', stderr: '' }),
            async () => { const copy = list.slice(); await tick(); if (failRead) { failRead = false; throw new Error('read'); } return copy; },
            async (d) => { await tick(); list = d; return { errno: 0 }; }, () => {}, (k) => k, async () => {}, () => {},
            { getElementById: () => ({ children: [1] }) }, '/nm');
        const card = () => ({ remove() {}, style: {} });
        await Promise.all([apiQ.removeExclusion('10123', 'x', card()), apiQ.removeExclusion('10456', 'x', card()), apiQ.addExclusion('10789', 'x', 'p')]);
        if (JSON.stringify(list.map((a) => a.uid)) !== '["10789"]') fail(`concurrent exclusion changes saved ${JSON.stringify(list)}`);
        failRead = true;
        await Promise.all([apiQ.addExclusion('10111', 'x', 'p'), apiQ.addExclusion('10222', 'x', 'p')]);
        if (JSON.stringify(list.map((a) => a.uid)) !== '["10789","10222"]') fail(`exclusion change after a failed one saved ${JSON.stringify(list)}`);
        // the clear buttons wait for an add in progress, which then cannot write its entry back over the clear
        const btns = { 'btn-clear-uids-only': {}, 'btn-clear-all': {} };
        const execs = [];
        new Function('document', 'exec', 'showToast', 'translate', 'renderThemePicker', 'FILES', 'NM_BIN', 'MOD_DIR',
            'setDumpNowVisible', 'writeExclusionsJson', 'loadModules', 'loadExclusions', 'withExclusionList',
            'let optionsInitialized;\n' + extract('initOptionsUI') + '\nreturn initOptionsUI;')(
            { querySelector: () => null, getElementById: (id) => btns[id] || null },
            async (c) => { execs.push(c); return { errno: 0, stdout: '', stderr: '' }; }, () => {}, (k) => k, () => {},
            { disable: '/d', dump_rules: '/r', isolated: '/i' }, '/nm', '/m', () => {},
            async (d) => { await tick(); list = d; return { errno: 0 }; }, () => {}, () => {}, apiQ.withExclusionList)();
        for (const id of Object.keys(btns)) {
            list = [{ uid: '10123' }];
            await Promise.all([apiQ.addExclusion('10333', 'x', 'p'), btns[id].onclick()]);
            if (list.length) fail(`${id} during an add left ${JSON.stringify(list)}`);
        }
    }

    // a search keystroke during the app-list refresh: the refresh's wait for the list still ends (its finally hides
    // the pull-to-refresh indicator), and the list is rendered once, for the newest search text
    {
        const rendered = [];
        const far = new Function('renderFilteredApps', STATE + 'let filterTimeout;\n' + (src.match(/^let filterResolve.*\n/m) || [''])[0] +
            extract('filterAndRender') + '\nreturn filterAndRender;')((t) => rendered.push(t));
        let done = false;
        const refresh = far('a').then(() => { done = true; });
        const typed = far('ab');
        await Promise.race([Promise.all([refresh, typed]), new Promise((r) => setTimeout(r, 1000))]);
        if (!done || JSON.stringify(rendered) !== '["ab"]') fail(`superseded filterAndRender: refresh ended=${done} rendered=${JSON.stringify(rendered)}`);
    }

    // a locale switch: a text the new locale lacks shows the English one, not the previous locale's; a text missing
    // from English too keeps the HTML text
    {
        const node = (key, text) => ({ dataset: { i18n: key }, textContent: text });
        const nodes = [node('only_en', 'html'), node('nowhere', 'html')];
        const tStart = src.indexOf('const TPL_RE = '), tEnd = src.indexOf('\n};\n', tStart);
        const setLoc = new Function('fetch', 'document', 'localStorage', 'LOCALE_NAMES', 'RTL_LOCALES', 'formatNumber',
            'renderLanguagePicker', 'renderThemePicker', 'viewLoadState', 'refreshCurrentView',
            "let activeLocale = 'en', translations = {};\nconst translationsCache = { en: { only_en: 'E' }, fr: { only_en: 'F' }, de: {} };\n" +
            'let cachedI18nNodes = null;\n' + src.slice(tStart, tEnd + 3) + '\n' + extract('setAppLocale') + '\nreturn setAppLocale;')(
            async () => ({ ok: false }), { documentElement: {}, querySelectorAll: () => nodes, querySelector: () => null }, { setItem() {} },
            { en: 1, fr: 1, de: 1 }, new Set(), String, () => {}, () => {}, {}, () => {});
        try {
            await setLoc('fr', false);
            await setLoc('de', false);
            if (nodes[0].textContent !== 'E' || nodes[1].textContent !== 'html')
                fail(`locale fr -> de: only_en=${nodes[0].textContent} nowhere=${nodes[1].textContent}`);
        } catch (e) { fail(`setAppLocale: ${e.message}`); }
    }

    // an exclusion saved with leading zeros (lists written before the uid was saved as a number) keeps its app label:
    // the card of the uid the kernel lists finds the saved entry
    {
        const cards = [];
        const load = new Function('document', 'readUiState', 'requestAnimationFrame', 'buildExclusionCard', 'renderEmptyState',
            'renderTextState', 'showToast', 'translate',
            STATE + withHelpers(extract('parseExclusionsJson') + '\n' + extract('loadExclusions'),
                ['readUiState', 'buildExclusionCard', 'renderEmptyState', 'renderTextState', 'showToast', 'translate']) + '\nreturn loadExclusions;')(
            { getElementById: () => ({ replaceChildren() {}, classList: { add() {} } }), createDocumentFragment: () => ({ appendChild() {} }) },
            async () => ({ uids: '[10123]', exclusions: '[{"uid":"010123","label":"Bank","pkg":"p.bank"}]' }),
            (f) => f(), (uid, app) => { cards.push({ uid, app }); return {}; }, () => {}, () => {}, () => {}, (k) => k);
        try {
            await load();
            if (cards.length !== 1 || !cards[0].app || cards[0].app.label !== 'Bank')
                fail(`exclusion saved as 010123, kernel lists 10123: card ${JSON.stringify(cards)}`);
        } catch (e) { fail(`loadExclusions: ${e.message}`); }
    }

    // the theme colour read from the page: a near-gray --primary (saturation 1-9 %) is not taken as the seed, a coloured one is
    {
        const primary = (vars) => new Function('document', 'getComputedStyle',
            'let _nmLastAppliedPrimary = null;\n' + extract('hexToHSL') + '\n' + extract('normalizeColor') + '\n' + extract('isBaselineGray') +
            '\n' + extract('readThemePrimary') + '\nreturn readThemePrimary;')(
            { documentElement: {}, body: null, querySelector: () => null },
            () => ({ getPropertyValue: (n) => vars[n] || '' }))();
        try {
            const gray = primary({ '--primary': '#807a85', '--md-sys-color-primary': '#1e88e5' });
            const blue = primary({ '--primary': '#1e88e5' });
            if (gray !== '#1e88e5' || blue !== '#1e88e5')
                fail(`readThemePrimary: near-gray --primary gave ${gray}, a blue one gave ${blue} (want #1e88e5 both)`);
        } catch (e) { fail(`readThemePrimary: ${e.message}`); }
    }

    // hot action of external modules, against an nm in memory: del and add change its rules, failOn fails one command
    {
        const root = fs.mkdtempSync(path.join(os.tmpdir(), 'nm-webui-')), disable = path.join(root, 'disable');
        const A = '/data/adb/modules/alpha', B = '/data/adb/modules/beta';
        const rule = (n, real, more) => ({ virtual: `/system/${n}`, real, ...more });
        // what the page keeps beside its functions and is empty at the start: externalSnapshots, and what else a load or unload may need
        const kept = src.match(/^(?:const \w+ = new (?:Weak)?(?:Map|Set)\(\)|let \w+ = (?:\d+|null|false));.*\n/gm);
        const hot = (rules) => {
            const nm = { rules, failOn: null };
            const names = ['shellQuote', 'ruleUidArgs', 'ruleAddCmd', 'ruleDelCmd', 'getExternalRules', 'unloadExternalModule', 'loadExternalModule'];
            const fns = new Function('exec', 'NM_BIN', 'MOD_DIR', 'FILES', withHelpers([pick(/const shellQuote = .*\n/), ...kept,
                ...names.slice(1).map((n) => extract(n))].join('\n'), ['exec', 'NM_BIN', 'MOD_DIR', 'FILES']) + `\nreturn { ${names.join(', ')} };`)(async (c) => {
                const guard = c.match(/^if (\[ -f \S+ \]); then [^;]*; false; else (\/nm .*); fi$/s);
                if (guard && !spawnSync('sh', ['-c', guard[1]]).status) return { errno: 1, stdout: '', stderr: 'Safe Mode is on' };
                if (guard) c = guard[2];
                if (!c.startsWith('/nm ')) return { errno: spawnSync('sh', ['-c', c]).status, stdout: '', stderr: '' };
                if (nm.failOn && nm.failOn(c)) return { errno: 1, stdout: '', stderr: 'nm failed' };
                if (c.startsWith('/nm rule list ')) return { errno: 0, stdout: JSON.stringify(nm.rules), stderr: '' };
                if (c.startsWith('/nm rule del ')) nm.rules = nm.rules.filter((r) => fns.ruleDelCmd(r) !== c);
                else nm.rules = nm.rules.concat(nm.all.find((r) => fns.ruleAddCmd(r) === c) || { added: c });
                if (nm.after) nm.after(c);
                return { errno: 0, stdout: '', stderr: '' };
            }, '/nm', '/data/adb/modules', { disable });
            nm.all = rules;
            nm.try = async (name) => { try { await fns[name]('alpha'); return ''; } catch (e) { return e.message || 'error'; } };
            nm.list = () => nm.rules.map((r) => r.added || `${r.virtual}${r.uid ? `@${r.uid}` : ''}`).sort().join(' ');
            return nm;
        };
        try {
            // an nm that does not know --mod lists every rule: only those of the module go
            let nm = hot([rule('a', `${A}/a`), rule('b', `${B}/b`), rule('c', `${A}2/c`), { virtual: '/system/w', whiteout: true }, { virtual: '/system/d', virtual_dir: true }]);
            let err = await nm.try('unloadExternalModule');
            if (err || nm.list() !== '/system/b /system/c /system/d /system/w') fail(`external unload, foreign rules: left ${nm.list()} (${err})`);
            // a module directory that is a symlink: nm lists the rules by the resolved path, the unload refuses with a message
            nm = hot([rule('b', `${B}/b`)]);
            err = await nm.try('unloadExternalModule');
            if (!err || nm.list() !== '/system/b') fail(`external unload, symlinked module directory: left ${nm.list()} (${err})`);

            // Safe Mode: a load is refused with a message and adds nothing; without the file it adds the rules
            nm = hot([rule('a', `${A}/a`)]);
            await nm.try('unloadExternalModule');
            fs.writeFileSync(disable, '');
            err = await nm.try('loadExternalModule');
            if (!err || nm.list()) fail(`external load, Safe Mode on: added ${nm.list()} (${err})`);
            fs.rmSync(disable);
            err = await nm.try('loadExternalModule');
            if (err || nm.list() !== '/system/a') fail(`external load, Safe Mode off again: rules ${nm.list()} (${err})`);

            // Safe Mode turned on during a load: the rules after that are not added, the next load brings them
            nm = hot([rule('a', `${A}/a`), rule('b', `${A}/b`)]);
            await nm.try('unloadExternalModule');
            nm.after = () => fs.writeFileSync(disable, '');
            err = await nm.try('loadExternalModule');
            if (!/Safe Mode/.test(err) || nm.list() !== '/system/a') fail(`external load, Safe Mode turned on during it: rules ${nm.list()} (${err})`);
            nm.after = null;
            fs.rmSync(disable);
            err = await nm.try('loadExternalModule');
            if (err || nm.list() !== '/system/a /system/b') fail(`external load after that: rules ${nm.list()} (${err})`);

            // an unload that fails half way and is tried again, then a load that does the same: every rule is back, once
            const three = [rule('a', `${A}/a`), rule('b', `${A}/b`, { uid: 10123, uid_end: 10123 }), rule('b', `${A}/b2`, { uid: 10456, uid_end: 10456 })];
            const all = '/system/a /system/b@10123 /system/b@10456';
            nm = hot(three);
            nm.failOn = (c) => c.startsWith('/nm rule del ') && c.includes('10123');
            if (!await nm.try('unloadExternalModule')) fail('external unload, half way: the failure is not reported');
            nm.failOn = null;
            await nm.try('unloadExternalModule');
            nm.failOn = (c) => c.startsWith('/nm rule add ') && c.includes('10123');
            await nm.try('loadExternalModule');
            nm.failOn = null;
            await nm.try('loadExternalModule');
            if (nm.list() !== all) fail(`external unload, half way and again: load restored ${nm.list()}, want ${all}`);
            // a rule that was loaded again has left the snapshot: gone since, it does not come back with the next load
            nm.rules = nm.rules.slice(1);
            const left = nm.list();
            await nm.try('unloadExternalModule');
            await nm.try('loadExternalModule');
            if (nm.list() !== left) fail(`external snapshot after a load: next load restored ${nm.list()}, want ${left}`);

            // a replaced backing file is listed with " (deleted)": the load adds the path of the file that is there now
            nm = hot([rule('a', `${A}/a (deleted)`)]);
            await nm.try('unloadExternalModule');
            await nm.try('loadExternalModule');
            if (nm.list() !== `/nm rule add '/system/a' '${A}/a'`) fail(`external snapshot, replaced backing file: ${nm.list()}`);

            // a range comes back with its exclusion: without it the driver refuses it beside the rule of the excluded uid
            const scoped = [rule('a', `${A}/range`, { uid: 10000, uid_end: 19999, deny_start: 10123, deny_end: 10123 }), rule('a', `${A}/own`, { uid: 10123, uid_end: 10123 }),
                rule('b', `${A}/most`, { uid: 0, uid_end: 4294967295, deny_start: 10050, deny_end: 10060 })], added = [];
            nm = hot(scoped);
            nm.after = (c) => { if (c.startsWith('/nm rule add ')) added.push(c); };
            await nm.try('unloadExternalModule');
            if (nm.list()) fail(`external unload, ranges with an exclusion: left ${nm.list()}`);
            err = await nm.try('loadExternalModule');
            const wantAdded = [`/nm rule add --uid-range 10000-19999 --uid-excluded 10123-10123 '/system/a' '${A}/range'`, `/nm rule add --uid 10123 '/system/a' '${A}/own'`,
                `/nm rule add --uid-range 0-4294967295 --uid-excluded 10050-10060 '/system/b' '${A}/most'`];
            if (err || added.sort().join('\n') !== wantAdded.sort().join('\n')) fail(`external load, ranges with an exclusion: ${added.join('; ')} (${err})`);
        } finally { fs.rmSync(root, { recursive: true, force: true }); }
    }

    // the module cards, as a person uses them: the whole page over a small DOM, ksu.exec with a real sh, and an nm that
    // keeps its rules in a file and answers as the real one does. Checked is what a tap leaves behind: rules, markers,
    // messages and what the card shows. ksu.exec works as in the managers: the command goes to the input of a running
    // shell with a line behind it that prints its status, so a command that ends the shell itself (exit) has errno 1
    // whatever it said; stdout and stderr come without the last newline, in a later turn
    {
        const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'nm-webui-')));
        const mods = `${root}/adb/modules`, data = `${root}/adb/nomount`, state = `${root}/state`, safe = `${data}/disable`;
        // nm: "refuse" and "keep" hold "<virtual path> <errno>" of the rules the driver does not add or delete (the other
        // rules of a request are done, the first error is its status); "cut" ends nm without a status line once that many
        // rules are done; "late" is the errno of an unload that fails after its rules are gone; "gone": no driver;
        // "listless": only the module list fails. A rule is known by its path and uid range, a missing file is refused
        // with errno 2, a delete of an unknown rule is no error; errno 7 is a path that is too long: rule add and rule del
        // then end with status 3 and without a word
        const NM = `#!/bin/sh
S='${state}'; M='${mods}'; R=$S/rules; T='	'
printf '%s\\n' "$*" >> "$S/calls"
gone() { [ -f "$S/gone" ] && echo 'nm: no NoMount driver answered: errno 19' >&2; }
errno_of() { while read -r p e; do [ "$p" = "$2" ] && { echo "$e"; return; }; done < "$S/$1"; }
drop() { while IFS="$T" read -r v u r; do [ "$v$T$u" = "$1$T$2" ] || printf '%s\\t%s\\t%s\\n' "$v" "$u" "$r"; done < "$R" > "$R.new"; mv "$R.new" "$R"; }
add() { e=$(errno_of refuse "$1"); [ -n "$e" ] || [ -e "$3" ] || e=2; [ -z "$e" ] || return "$e"; drop "$1" "$2"; printf '%s\\t%s\\t%s\\n' "$1" "$2" "$3" >> "$R"; }
del() { e=$(errno_of keep "$1"); [ -z "$e" ] || return "$e"; drop "$1" "$2"; }
case "$1 $2" in
"module load"|"module unload")
    rc=0; n=0; cut=$(cat "$S/cut")
    if gone; then rc=19
    elif [ ! -d "$3" ]; then rc=2
    else for f in "$3"/system/etc/*; do
        [ -f "$f" ] || continue
        [ "$n" != "$cut" ] || kill -9 $$
        n=$((n + 1)); v=/system/etc/\${f##*/}
        if [ "$2" = load ]; then add "$v" - "$f"; else del "$v" -; fi
        e=$?; [ "$rc" -ne 0 ] || rc=$e
    done; fi
    [ "$n" != "$cut" ] || kill -9 $$
    [ "$2" = load ] || [ "$rc" -ne 0 ] || rc=$(cat "$S/late")
    [ "$rc" -eq 0 ] || echo "nm: module $2: errno $rc" >&2
    [ "$rc" -eq 0 ] || rc=1
    echo "nm_$2_status=$rc" >&2; exit "$rc" ;;
"module list")
    only=; for a in "$@"; do case $a in --only=*) only=\${a#--only=} ;; esac; done
    if gone; then echo 'nm: module list: errno 19' >&2; exit 1; fi
    if [ -f "$S/listless" ]; then echo 'nm: module list: errno 5' >&2; exit 1; fi
    printf '{\\n  "mods": ['; sep=
    for d in "$M"/*/; do
        d=\${d%/}; id=\${d##*/}
        [ "$id" != nomount ] && [ -f "$d/module.prop" ] || continue
        [ -z "$only" ] || [ "$only" = "$id" ] || continue
        n=0; while IFS="$T" read -r v u r; do case $r in "$d"/*) n=$((n + 1)) ;; esac; done < "$R"
        dis=false; [ ! -e "$d/disable" ] || dis=true
        skip=false; [ ! -e "$d/skip_mount" ] || skip=true
        inj=false; [ ! -d "$d/system" ] || inj=true
        printf '%s\\n    {"modId": "%s", "realName": "%s", "disable": %s, "skipMount": %s, "hasInjectable": %s, "fileCount": %s}' "$sep" "$id" "$id" $dis $skip $inj $n
        sep=,
    done
    printf '\\n  ]\\n}\\n' ;;
"rule list")
    root=; for a in "$@"; do case $a in --mod=*) root=$M/\${a#--mod=} ;; esac; done
    if gone; then echo '['; exit 1; fi
    echo '['; sep=
    while IFS="$T" read -r v u r; do
        case $r in "$root"/*) ;; *) continue ;; esac
        printf '%s  {"virtual": "%s", "real": "%s"' "$sep" "$v" "$r"; [ "$u" = - ] || printf ', "uid": %s, "uid_end": %s' "\${u%-*}" "\${u#*-}"
        printf '}'; sep=',
'
    done < "$R"
    printf '\\n]\\n' ;;
"rule add"|"rule del")
    what=$2; shift 2; u=-
    case $1 in --uid) u=$2-$2; shift 2 ;; --uid-range) u=$2; shift 2 ;; esac
    if gone; then exit 1; fi
    if [ "$what" = add ]; then add "$1" "$u" "$2"; else del "$1" "$u"; fi
    e=$?; [ "$e" -ne 7 ] || exit 3
    [ "$e" -eq 0 ] || { echo "nm: the driver refused the request: errno $e" >&2; exit 1; } ;;
*) echo "nm: not known here: $*" >&2; exit 1 ;;
esac
`;
        class Node { constructor() { this.childNodes = []; this.parent = null; } }
        class Text extends Node { constructor(t) { super(); this.textContent = t; } }
        class El extends Node {
            constructor(tag) { super(); Object.assign(this, { tag, attrs: {}, dataset: {}, style: { setProperty() {}, removeProperty() {} }, className: '', on: {}, checked: false, disabled: false, innerHTML: '' }); }
            get classList() {
                const list = () => this.className.split(/\s+/).filter(Boolean);
                const api = { contains: (c) => list().includes(c), add: (...c) => { this.className = [...new Set([...list(), ...c])].join(' '); },
                    remove: (...c) => { this.className = list().filter((x) => !c.includes(x)).join(' '); },
                    toggle: (c, want = !api.contains(c)) => { want ? api.add(c) : api.remove(c); return want; } };
                return api;
            }
            get textContent() { return this.childNodes.map((c) => c.textContent).join(''); }
            set textContent(v) { this.childNodes = [new Text(String(v))]; }
            setAttribute(k, v) { this.attrs[k] = String(v); }
            getAttribute(k) { return this.attrs[k] ?? null; }
            appendChild(c) { for (const x of c.tag === '#fragment' ? c.childNodes.slice() : [c]) { x.parent = this; this.childNodes.push(x); } return c; }
            replaceChildren(...c) { this.childNodes = []; c.forEach((x) => this.appendChild(x)); }
            matches(s) { return s.split('.').every((p, i) => (i ? this.classList.contains(p) : !p || p === this.tag)); }
            closest(s) { for (let e = this; e; e = e.parent) if (e.matches(s)) return e; return null; }
            querySelectorAll(s) { return this.childNodes.filter((c) => c instanceof El).flatMap((c) => [...(c.matches(s) ? [c] : []), ...c.querySelectorAll(s)]); }
            querySelector(s) { return this.querySelectorAll(s)[0] || null; }
            addEventListener(type, f) { (this.on[type] ||= []).push(f); }
            fire(type) {
                const ev = { type, target: this, preventDefault() {}, stopPropagation() {} }, runs = [];
                for (let e = this; e; e = e.parent) for (const f of e.on[type] || []) runs.push(f(ev));
                return Promise.all(runs);
            }
        }
        const pageSrc = src.split('/data/adb').join(`${root}/adb`) + '\nreturn { setAppLocale, setDriverAvailable, initDelegationAndAttach, loadModules, exec };';
        // before(cmd): what else happens on the device right before a command of the page runs. slow: some managers run every
        // command on a thread of its own, so commands overlap; one that matches runs only once no other is left
        const openPage = async () => {
            const ids = {}, store = {}, window = { addEventListener() {} };
            const p = { toasts: [], before: null, slow: null, running: 0 };
            const document = { documentElement: new El('html'), body: new El('body'), getElementById: (i) => ids[i] ||= new El('div'), createElement: (t) => new El(t),
                createTextNode: (t) => new Text(t), createDocumentFragment: () => new El('#fragment'), querySelector: () => null, addEventListener() {},
                querySelectorAll: (s) => (s === '#modules-list .module-card' ? ids['modules-list'].querySelectorAll('.module-card') : []) };
            const ksu = { toast: (m) => { p.toasts.push(String(m)); }, async exec(cmd, opt, cb) {
                if (p.before) p.before(cmd);
                p.running++;
                if (p.slow?.test(cmd)) for (let quiet = 0; quiet < 5; quiet++) { await new Promise((r) => setImmediate(r)); if (p.running > 1) quiet = -1; }
                const end = '-end-of-command-', r = spawnSync('sh', [], { encoding: 'utf8', cwd: root,
                    input: `${cmd}\n__RET=$?;echo ${end};echo ${end} >&2;echo $__RET;unset __RET\n` });
                const [out, code] = r.stdout.split(end), text = (s) => s.split(end)[0].replace(/\n$/, '');
                setImmediate(() => { p.running--; window[cb](code === undefined ? 1 : parseInt(code, 10), text(out), text(r.stderr)); });
            } };
            const env = { document, window, ksu, Node, HTMLElement: class {}, HTMLImageElement: class {}, customElements: { define() {} },
                localStorage: { getItem: (k) => store[k] ?? null, setItem: (k, v) => { store[k] = String(v); } }, history: { replaceState() {}, pushState() {}, back() {}, go() {} },
                matchMedia: () => ({ matches: false, addEventListener() {} }), getComputedStyle: () => ({ getPropertyValue: () => '' }), navigator: { language: 'en' },
                requestAnimationFrame: (f) => setImmediate(f), cancelAnimationFrame() {}, IntersectionObserver: class { observe() {} disconnect() {} },
                fetch: async (u) => ({ ok: true, json: async () => JSON.parse(fs.readFileSync(path.join(path.dirname(process.argv[2]), u), 'utf8')) }) };
            const app = new Function(...Object.keys(env), pageSrc)(...Object.values(env));
            const card = (id) => ids['modules-list'].querySelectorAll('.module-card').find((c) => c.dataset.moduleId === id);
            const settle = async (work) => { await work; for (let quiet = 0; quiet < 5; quiet++) { await new Promise((r) => setImmediate(r)); if (p.running) quiet = -1; } };
            p.hot = (id) => settle(card(id).querySelector('.btn-hot-action').fire('click'));
            p.skip = (id) => settle(card(id).querySelector('.btn-skip-action').fire('click'));
            p.flip = (id) => { const s = card(id).querySelector('.switch-input'); s.checked = !s.checked; return settle(s.fire('change')); };
            p.refresh = () => settle(app.loadModules());
            p.exec = (command) => app.exec(command);
            p.redraw = () => app.loadModules(); // the same, done when the new cards are there, whatever else still runs
            // "<status>, <files>, <hot button>, <switch>", and what a busy card would still show
            p.look = (id) => {
                const c = card(id);
                if (!c) return 'no card';
                const chip = c.querySelector('.files-chip'), hot = c.querySelector('.btn-hot-action'), sw = c.querySelector('.switch-input');
                return [c.querySelector('.status-chip').textContent, chip.style.display === 'none' ? 'no files' : c.querySelector('.files-count-text').textContent,
                    hot.textContent, ...(sw ? [sw.checked ? 'on' : 'off'] : []), ...(hot.disabled || (sw && sw.closest('.custom-switch').dataset.busy) ? ['busy'] : [])].join(', ');
            };
            await app.setAppLocale('en', false);
            app.initDelegationAndAttach();
            app.setDriverAvailable(true);
            await p.refresh();
            return p;
        };
        const put = (f, text = '') => fs.writeFileSync(f, text), there = (f) => fs.lstatSync(f, { throwIfNoEntry: false }) !== undefined;
        const set = (name, text) => put(`${state}/${name}`, text ? `${text}\n` : '');
        // a module with files of its own under system/etc, marked with the files of `marks`
        const mod = (id, files, ...marks) => {
            fs.mkdirSync(`${mods}/${id}/system/etc`, { recursive: true });
            put(`${mods}/${id}/module.prop`, `id=${id}\n`);
            for (const f of files) put(`${mods}/${id}/system/etc/${f}`);
            for (const m of marks) put(`${mods}/${id}/${m}`);
        };
        // a module without a partition folder, whose own script added its rules: "<name>" or "<name>@<uid>"
        const external = (id, files) => {
            fs.mkdirSync(`${mods}/${id}/files`, { recursive: true });
            put(`${mods}/${id}/module.prop`, `id=${id}\n`);
            for (const f of files) {
                const [name, uid] = f.split('@');
                put(`${mods}/${id}/files/${f}`);
                fs.appendFileSync(`${state}/rules`, `/system/etc/${name}\t${uid ? `${uid}-${uid}` : '-'}\t${mods}/${id}/files/${f}\n`);
            }
        };
        const marked = (id, m = 'disable') => there(`${mods}/${id}/${m}`);
        const rulesNow = () => fs.readFileSync(`${state}/rules`, 'utf8').split('\n').filter(Boolean).map((l) => l.split('\t'))
            .map(([v, u]) => v.replace('/system/etc/', '') + (u === '-' ? '' : `@${u.split('-')[0]}`)).sort().join(' ');
        const calls = () => fs.readFileSync(`${state}/calls`, 'utf8').split('\n').filter(Boolean).map((l) => l.split(`${mods}/`).join(''));
        const row = async (name, run) => {
            fs.rmSync(`${root}/adb`, { recursive: true, force: true });
            fs.rmSync(state, { recursive: true, force: true });
            for (const d of [`${mods}/nomount/bin`, data, state]) fs.mkdirSync(d, { recursive: true });
            for (const f of ['rules', 'calls', 'refuse', 'keep', 'cut']) set(f);
            set('late', '0');
            fs.writeFileSync(`${mods}/nomount/bin/nm`, NM, { mode: 0o755 });
            const wrong = [];
            const is = (what, got, want) => { if (got !== want) wrong.push(`${what}: ${JSON.stringify(got)}, want ${JSON.stringify(want)}`); };
            try { await run(is); } catch (e) { wrong.push(e.stack); }
            if (wrong.length) fail(`module card, ${name}: ${wrong.join('; ')}`);
        };
        const quiet = (p) => p.toasts.join(' | '), says = (p, re) => (re.test(p.toasts[0] || '') ? 'said' : `messages ${JSON.stringify(p.toasts)}`);
        const loadCmd = (c) => /\bmodule load\b/.test(c);
        try {
            // Safe Mode: nothing is injected by a tap, the button says why; the switch is about the boots after Safe Mode
            await row('Hot Load while Safe Mode is on injects nothing and says why', async (is) => {
                mod('alpha', ['a', 'b']);
                const p = await openPage();
                put(safe);
                await p.hot('alpha');
                is('rules', rulesNow(), '');
                is('message', says(p, /Safe Mode is on/i), 'said');
                is('card', p.look('alpha'), 'Inactive, no files, Hot Load, on');
                is('disable marker', marked('alpha'), false);
                fs.rmSync(safe);
                await p.hot('alpha');
                is('rules after Safe Mode', rulesNow(), 'a b');
                is('card after Safe Mode', p.look('alpha'), 'Active, 2 files, Hot Unload, on');
            });
            await row('Hot Load of a disabled module while Safe Mode is on injects nothing', async (is) => {
                mod('alpha', ['a'], 'disable');
                put(safe);
                const p = await openPage();
                await p.hot('alpha');
                is('rules', rulesNow(), '');
                is('card', p.look('alpha'), 'Disabled, no files, Hot Load, off');
                is('disable marker', marked('alpha'), true);
            });
            await row('Safe Mode turned on right before the load command of Hot Load', async (is) => {
                mod('alpha', ['a']);
                const p = await openPage();
                p.before = (c) => { if (loadCmd(c)) put(safe); };
                await p.hot('alpha');
                is('rules', rulesNow(), '');
                is('message', says(p, /Safe Mode is on/i), 'said');
            });
            await row('switched on while Safe Mode is on: enabled for later, nothing injected, no error', async (is) => {
                mod('alpha', ['a', 'b'], 'disable');
                put(safe);
                const p = await openPage();
                await p.flip('alpha');
                is('rules', rulesNow(), '');
                is('disable marker', marked('alpha'), false);
                is('card', p.look('alpha'), 'Inactive, no files, Hot Load, on');
                is('error', p.toasts.some((t) => /^Error/.test(t)), false);
                is('Safe Mode', there(safe), true);
            });
            await row('Safe Mode turned on right before the load command of the switch', async (is) => {
                mod('alpha', ['a'], 'disable');
                const p = await openPage();
                p.before = (c) => { if (loadCmd(c)) put(safe); };
                await p.flip('alpha');
                is('rules', rulesNow(), there(safe) ? '' : 'a');
                is('disable marker', marked('alpha'), false);
                is('switch', p.look('alpha').split(', ')[3], 'on');
            });

            // skip_mount: the switch does what the next boot does with the module, and that boot leaves it out
            await row('a skipped module switched on is enabled and not injected', async (is) => {
                mod('alpha', ['a', 'b'], 'disable', 'skip_mount');
                const p = await openPage();
                await p.flip('alpha');
                is('rules', rulesNow(), '');
                is('disable marker', marked('alpha'), false);
                is('skip_mount', marked('alpha', 'skip_mount'), true);
                is('card', p.look('alpha'), 'Skipped, no files, Hot Load, on');
                is('messages', quiet(p), '');
            });
            await row('a skipped module that was hot loaded, switched off and on: its files stay out', async (is) => {
                mod('alpha', ['a'], 'skip_mount');
                const p = await openPage();
                await p.hot('alpha');
                await p.flip('alpha');
                is('rules after off', rulesNow(), '');
                await p.flip('alpha');
                is('rules after on', rulesNow(), '');
                is('card', p.look('alpha'), 'Skipped, no files, Hot Load, on');
                is('messages', quiet(p), '');
            });
            await row('a skipped module switched on while Safe Mode is on is enabled and not injected', async (is) => {
                mod('alpha', ['a'], 'disable', 'skip_mount');
                put(safe);
                const p = await openPage();
                await p.flip('alpha');
                is('rules', rulesNow(), '');
                is('disable marker', marked('alpha'), false);
                is('card', p.look('alpha'), 'Skipped, no files, Hot Load, on');
            });
            await row('a module skipped after the page was opened, by its button or by another program, is not injected by the switch', async (is) => {
                mod('alpha', ['a']);
                mod('beta', ['b']);
                const p = await openPage();
                await p.skip('alpha');
                put(`${mods}/beta/skip_mount`);
                for (const id of ['alpha', 'beta']) {
                    await p.flip(id);
                    await p.flip(id);
                }
                is('rules', rulesNow(), '');
                is('disable markers', `${marked('alpha')} ${marked('beta')}`, 'false false');
                is('cards', `${p.look('alpha')}; ${p.look('beta')}`, 'Skipped, no files, Hot Load, on; Skipped, no files, Hot Load, on');
                is('messages', quiet(p), '');
            });

            // a load or unload that failed, or worked in part: the error, and a card with what is injected now
            await row('Hot Load that the driver refuses in part shows the injected files', async (is) => {
                mod('alpha', ['a', 'b', 'c']);
                set('refuse', '/system/etc/b 20');
                const p = await openPage();
                await p.hot('alpha');
                is('rules', rulesNow(), 'a c');
                is('message', says(p, /errno 20\b/), 'said');
                is('card', p.look('alpha'), 'Active, 2 files, Hot Unload, on');
                await p.hot('alpha');
                is('rules after the next tap', rulesNow(), '');
            });
            await row('Hot Load that ends without a status shows the injected files', async (is) => {
                mod('alpha', ['a', 'b', 'c']);
                set('cut', '1');
                const p = await openPage();
                await p.hot('alpha');
                is('rules', rulesNow(), 'a');
                is('messages', p.toasts.length, 1);
                is('card', p.look('alpha'), 'Active, 1 files, Hot Unload, on');
            });
            await row('switched on with a load refused in part: disabled again, the card shows the injected files', async (is) => {
                mod('alpha', ['a', 'b', 'c'], 'disable');
                set('refuse', '/system/etc/a 20');
                const p = await openPage();
                await p.flip('alpha');
                is('rules', rulesNow(), 'b c');
                is('disable marker', marked('alpha'), true);
                is('message', says(p, /errno 20\b/), 'said');
                is('card', p.look('alpha'), 'Loaded, 2 files, Hot Unload, off');
            });
            await row('Hot Unload that fails in part shows the files that are left', async (is) => {
                mod('alpha', ['a', 'b', 'c']);
                const p = await openPage();
                await p.hot('alpha');
                set('keep', '/system/etc/b 5');
                await p.hot('alpha');
                is('rules', rulesNow(), 'b');
                is('message', says(p, /errno 5\b/), 'said');
                is('card', p.look('alpha'), 'Active, 1 files, Hot Unload, on');
            });
            await row('Hot Unload that fails after the last file went shows none', async (is) => {
                mod('alpha', ['a', 'b']);
                const p = await openPage();
                await p.hot('alpha');
                set('late', '5');
                await p.hot('alpha');
                is('rules', rulesNow(), '');
                is('message', says(p, /errno 5\b/), 'said');
                is('card', p.look('alpha'), 'Inactive, no files, Hot Load, on');
            });
            await row('switched off with an unload that fails in part: enabled again, the card shows the files that are left', async (is) => {
                mod('alpha', ['a', 'b', 'c']);
                const p = await openPage();
                await p.hot('alpha');
                set('keep', '/system/etc/b 5');
                await p.flip('alpha');
                is('rules', rulesNow(), 'b');
                is('disable marker', marked('alpha'), false);
                is('message', says(p, /errno 5\b/), 'said');
                is('card', p.look('alpha'), 'Active, 1 files, Hot Unload, on');
            });
            await row('Hot Unload of an external module that fails in part shows the files that are left', async (is) => {
                external('ext', ['a', 'b', 'c']);
                set('keep', '/system/etc/b 5');
                const p = await openPage();
                await p.hot('ext');
                is('message', says(p, /errno 5\b/), 'said');
                is('card', p.look('ext'), `Active, ${rulesNow().split(' ').length} files, Hot Unload`);
            });

            await row('Hot Load of an external module that the driver refuses in part shows the injected files', async (is) => {
                external('ext', ['a', 'b']);
                const p = await openPage();
                await p.hot('ext');
                set('refuse', '/system/etc/b 20');
                await p.hot('ext');
                is('rules', rulesNow(), 'a');
                is('message', says(p, /errno 20\b/), 'said');
                is('card', p.look('ext'), 'Active, 1 files, Hot Unload');
            });

            // a rule that is refused stays saved. `rest` is what a person does next, whatever the button says after a refresh
            // of the list: all out, then all in
            const rest = async (p, id) => {
                await p.refresh();
                if (/Hot Unload/.test(p.look(id))) await p.hot(id);
                await p.hot(id);
            };

            // --- what stays as it is
            for (const [name, marks, off, on] of [
                ['an enabled module', [], 'Inactive, no files, Hot Load, on', 'Active, 2 files, Hot Unload, on'],
                ['a disabled module', ['disable'], 'Disabled, no files, Hot Load, off', 'Loaded, 2 files, Hot Unload, off'],
                ['a skipped module', ['skip_mount'], 'Skipped, no files, Hot Load, on', 'Loaded, 2 files, Hot Unload, on']])
                await row(`Hot Load and Hot Unload of ${name}`, async (is) => {
                    mod('alpha', ['a', 'b'], ...marks);
                    mod('beta', ['z']);
                    const p = await openPage();
                    is('card before', p.look('alpha'), off);
                    set('calls');
                    await p.hot('alpha');
                    is('rules', rulesNow(), 'a b');
                    is('card loaded', p.look('alpha'), on);
                    await p.hot('alpha');
                    is('rules after unload', rulesNow(), '');
                    is('card unloaded', p.look('alpha'), off);
                    is('nm commands', calls().join('; '), 'module load alpha; module list --json --only=alpha; module unload alpha; module list --json --only=alpha');
                    is('messages', quiet(p), '');
                    is('markers', ['disable', 'skip_mount'].filter((m) => marked('alpha', m)).join(), marks.join());
                });
            await row('switched off and on', async (is) => {
                mod('alpha', ['a', 'b']);
                const p = await openPage();
                await p.hot('alpha');
                set('calls');
                await p.flip('alpha');
                is('off', `${rulesNow()}|${marked('alpha')}|${p.look('alpha')}`, '|true|Disabled, no files, Hot Load, off');
                await p.flip('alpha');
                is('on', `${rulesNow()}|${marked('alpha')}|${p.look('alpha')}`, 'a b|false|Active, 2 files, Hot Unload, on');
                is('nm commands', calls().join('; '), 'module unload alpha; module list --json --only=alpha; module load alpha; module list --json --only=alpha');
                is('messages', quiet(p), '');
            });
            await row('Hot Unload and switching off while Safe Mode is on take the files out', async (is) => {
                mod('alpha', ['a']);
                mod('beta', ['b']);
                const p = await openPage();
                await p.hot('alpha');
                await p.hot('beta');
                put(safe);
                await p.hot('alpha');
                await p.flip('beta');
                is('rules', rulesNow(), '');
                is('cards', `${p.look('alpha')}; ${p.look('beta')}`, 'Inactive, no files, Hot Load, on; Disabled, no files, Hot Load, off');
                is('disable markers', `${marked('alpha')} ${marked('beta')}`, 'false true');
                is('messages', quiet(p), '');
            });
            await row('switched on with a load that is refused as a whole: disabled again', async (is) => {
                mod('alpha', ['a'], 'disable');
                set('refuse', '/system/etc/a 20');
                const p = await openPage();
                await p.flip('alpha');
                is('disable marker', marked('alpha'), true);
                is('card', p.look('alpha'), 'Disabled, no files, Hot Load, off');
                is('message', says(p, /errno 20\b/), 'said');
            });
            // a folder in the marker's place makes rm -f fail, a link into a missing folder makes touch fail, for root too
            for (const [name, marks] of [['a module', []], ['a skipped module', ['skip_mount']]])
                await row(`${name} switched on with a marker that cannot be removed: an error, nothing injected`, async (is) => {
                    mod('alpha', ['a'], ...marks);
                    fs.mkdirSync(`${mods}/alpha/disable`);
                    const p = await openPage();
                    await p.flip('alpha');
                    is('rules', rulesNow(), '');
                    is('card', p.look('alpha'), 'Disabled, no files, Hot Load, off');
                    is('messages', p.toasts.length, 1);
                });
            await row('switched off with a marker that cannot be written: an error, nothing unloaded', async (is) => {
                mod('alpha', ['a']);
                fs.symlinkSync('missing/folder', `${mods}/alpha/disable`);
                const p = await openPage();
                await p.hot('alpha');
                await p.flip('alpha');
                is('rules', rulesNow(), 'a');
                is('card', p.look('alpha'), 'Active, 1 files, Hot Unload, on');
                is('messages', p.toasts.length, 1);
            });
            await row('the list cannot be read after a failed load or unload: only the first error is shown, the button works on', async (is) => {
                mod('alpha', ['a']);
                mod('beta', ['b'], 'disable');
                const p = await openPage();
                set('refuse', '/system/etc/a 20\n/system/etc/b 20');
                set('listless');
                await p.hot('alpha');
                is('messages of Hot Load', p.toasts.length === 1 && says(p, /errno 20\b/), 'said');
                is('card', p.look('alpha'), 'Inactive, no files, Hot Load, on');
                p.toasts.length = 0;
                await p.flip('beta');
                is('messages of the switch', p.toasts.length === 1 && says(p, /errno 20\b/), 'said');
                is('switch', p.look('beta').split(', ').slice(3).join(), 'off');
                is('disable marker', marked('beta'), true);
                fs.rmSync(`${state}/listless`);
                set('refuse');
                await p.hot('alpha');
                is('card once it works', p.look('alpha'), 'Active, 1 files, Hot Unload, on');
                p.toasts.length = 0;
                set('gone');
                await p.hot('alpha');
                is('messages of Hot Unload without a driver', p.toasts.length === 1 && says(p, /module unload/), 'said');
                is('card without a driver', p.look('alpha'), 'Active, 1 files, Hot Unload, on');
            });
            await row('a skipped module that is unskipped after the page was opened is injected by the switch', async (is) => {
                mod('alpha', ['a'], 'disable', 'skip_mount');
                mod('beta', ['b'], 'disable', 'skip_mount');
                const p = await openPage();
                await p.skip('alpha');
                fs.rmSync(`${mods}/beta/skip_mount`);
                await p.flip('alpha');
                await p.flip('beta');
                is('rules', rulesNow(), 'a b');
                is('cards', `${p.look('alpha')}; ${p.look('beta')}`, Array(2).fill('Active, 1 files, Hot Unload, on').join('; '));
                is('messages', quiet(p), '');
            });
            // the change itself worked: nothing is taken back, and the person learns that the card may be out of date
            await row('the list cannot be read after a load or unload that worked: an error, the change stays, the button works on', async (is) => {
                mod('alpha', ['a']);
                mod('beta', ['b'], 'disable');
                const p = await openPage();
                const after = async (what, tap, rules) => {
                    p.toasts.length = 0;
                    set('listless');
                    await tap();
                    is(`${what}, rules`, rulesNow(), rules);
                    is(`${what}, messages`, p.toasts.length, 1);
                    is(`${what}, button`, /^Hot (Load|Unload)$/.test(p.look('alpha').split(', ')[2]) && !/busy/.test(p.look('alpha') + p.look('beta')), true);
                    fs.rmSync(`${state}/listless`);
                    await p.refresh();
                };
                await after('Hot Load', () => p.hot('alpha'), 'a');
                is('card', p.look('alpha'), 'Active, 1 files, Hot Unload, on');
                await after('Hot Unload', () => p.hot('alpha'), '');
                is('card', p.look('alpha'), 'Inactive, no files, Hot Load, on');
                await after('switched on', () => p.flip('beta'), 'b');
                is('disable marker', marked('beta'), false);
                await after('switched off', () => p.flip('beta'), '');
                is('disable marker', marked('beta'), true);
            });
            await row('two taps on Hot Load, two moves of the switch and two modules in the same moment', async (is) => {
                mod('alpha', ['a']);
                mod('beta', ['b'], 'disable');
                mod('delta', ['d']);
                const p = await openPage();
                set('calls');
                await Promise.all([p.hot('alpha'), p.hot('alpha'), p.flip('beta'), p.hot('delta')]);
                is('rules', rulesNow(), 'a b d');
                is('loads', calls().filter((c) => c.startsWith('module load')).sort().join('; '), 'module load alpha; module load beta; module load delta');
                is('cards', ['alpha', 'beta', 'delta'].map(p.look).join('; '), Array(3).fill('Active, 1 files, Hot Unload, on').join('; '));
                set('calls');
                const s = [p.flip('beta'), p.flip('beta')];
                await Promise.all(s);
                is('changes of a busy switch', calls().filter((c) => !c.startsWith('module list')).join('; '), 'module unload beta');
                is('messages', quiet(p), '');
            });
            await row('a module name with quotes, spaces and a command in it is only a name', async (is) => {
                const id = "o'dd $(touch pwned) x";
                mod(id, ['a']);
                const p = await openPage();
                await p.hot(id);
                is('rules after Hot Load', rulesNow(), 'a');
                await p.flip(id);
                is('off', `${rulesNow()}|${marked(id)}|${p.look(id)}`, '|true|Disabled, no files, Hot Load, off');
                await p.flip(id);
                is('on', `${rulesNow()}|${marked(id)}|${p.look(id)}`, 'a|false|Active, 1 files, Hot Unload, on');
                is('messages', quiet(p), '');
                is('command run', there(`${root}/pwned`), false);
            });
            await row('Skip and Unskip change the marker and leave the files as they are', async (is) => {
                mod('alpha', ['a']);
                const p = await openPage();
                await p.skip('alpha');
                is('skipped', `${marked('alpha', 'skip_mount')}|${p.look('alpha')}`, 'true|Skipped, no files, Hot Load, on');
                await p.skip('alpha');
                await p.hot('alpha');
                await p.skip('alpha');
                is('skipped while loaded', `${rulesNow()}|${p.look('alpha')}`, 'a|Loaded, 1 files, Hot Unload, on');
                is('messages', quiet(p), '');
            });
            await row('the page opened again after a load refused in part shows the injected files', async (is) => {
                mod('alpha', ['a', 'b']);
                set('refuse', '/system/etc/b 20');
                await (await openPage()).hot('alpha');
                const p = await openPage();
                is('card', p.look('alpha'), 'Active, 1 files, Hot Unload, on');
                await p.hot('alpha');
                is('rules after Hot Unload', rulesNow(), '');
            });
            await row('Hot Unload and Hot Load of an external module', async (is) => {
                external('ext', ['a', 'b@10123']);
                mod('alpha', ['z']);
                const p = await openPage();
                await p.hot('alpha');
                await p.hot('ext');
                is('unloaded', `${rulesNow()}|${p.look('ext')}`, 'z|Inactive, no files, Hot Load');
                set('calls');
                await p.hot('ext');
                is('loaded', `${rulesNow()}|${p.look('ext')}`, 'a b@10123 z|Active, 2 files, Hot Unload');
                is('nm commands', calls().join('; '), 'rule add /system/etc/a ext/files/a; rule add --uid 10123 /system/etc/b ext/files/b@10123; module list --json --only=ext');
                is('messages', quiet(p), '');
            });
            await row('Hot Load of an external module whose last file is missing, or with every rule refused, keeps them saved', async (is) => {
                external('ext', ['a', 'b']);
                const p = await openPage();
                await p.hot('ext');
                set('refuse', '/system/etc/a 20\n/system/etc/b 20');
                await p.hot('ext');
                is('all refused', `${rulesNow()}|${p.look('ext')}|${says(p, /errno 20\b/)}`, '|Inactive, no files, Hot Load|said');
                set('refuse');
                fs.rmSync(`${mods}/ext/files/b`);
                await p.hot('ext');
                is('last file missing', rulesNow(), 'a');
                put(`${mods}/ext/files/b`);
                await rest(p, 'ext');
                is('file back', rulesNow(), 'a b');
            });
            await row('Hot Load of an external module while Safe Mode is on, or turned on during it, adds nothing more', async (is) => {
                external('ext', ['a', 'b', 'c', 'd']);
                const p = await openPage();
                await p.hot('ext');
                put(safe);
                await p.hot('ext');
                is('Safe Mode on', `${rulesNow()}|${p.look('ext')}|${says(p, /Safe Mode is on/i)}`, '|Inactive, no files, Hot Load|said');
                fs.rmSync(safe);
                // the first file is missing, and Safe Mode comes on right before the rule of the last but one
                fs.rmSync(`${mods}/ext/files/a`);
                p.before = (c) => { if (/\brule add\b/.test(c) && c.includes('/system/etc/c')) put(safe); };
                await p.hot('ext');
                is('rules after Safe Mode came on', rulesNow().replace(/\bb\b/, ''), '');
                p.before = null;
                fs.rmSync(safe, { force: true });
                put(`${mods}/ext/files/a`);
                await rest(p, 'ext');
                is('Safe Mode off again', rulesNow(), 'a b c d');
            });
            await row('Hot Load of an external module that Safe Mode refused does not go on when Safe Mode ends meanwhile', async (is) => {
                external('ext', ['a', 'b', 'c', 'd']);
                const p = await openPage();
                await p.hot('ext');
                put(safe);
                let adds = 0;
                p.before = (c) => { if (/\brule add\b/.test(c) && ++adds === 2) fs.rmSync(safe); };
                await p.hot('ext');
                p.before = null;
                is('rules, message, rules tried', `${rulesNow()}|${says(p, /Safe Mode is on/i)}|${adds}`, '|said|1');
                fs.rmSync(safe, { force: true });
                await rest(p, 'ext');
                is('Safe Mode off again', rulesNow(), 'a b c d');
            });
            await row('Hot Load of an external module: a list that is refreshed meanwhile shows the files of the end', async (is) => {
                external('ext', ['a', 'b', 'c', 'd']);
                const p = await openPage();
                await p.hot('ext');
                set('refuse', '/system/etc/d 12');
                let drawn;
                p.before = (c) => { if (/\brule add\b/.test(c) && c.includes('/system/etc/c')) { p.before = null; drawn = p.refresh(); } };
                await p.hot('ext');
                await drawn;
                is('refreshed', !!drawn, true);
                is('rules', rulesNow(), 'a b c');
                is('card', p.look('ext'), 'Active, 3 files, Hot Unload');
            });

            // --- Hot Load of an external module: rules that are refused, and what is tapped beside a load that still runs
            const rule = (n) => new RegExp(`\\brule (?:add|del)\\b.*/etc/${n}'`);
            // the rules nm was asked to add since set('calls'), and those of them that a delete had taken out before
            const asked = (what) => {
                const out = new Set(), added = [], back = [];
                for (const c of calls()) {
                    const m = c.match(/^rule (add|del) (?:--uid (\d+) )?\/system\/etc\/(\S+)/), n = m && m[3] + (m[2] ? `@${m[2]}` : '');
                    if (!m) continue;
                    if (m[1] === 'del') out.add(n);
                    else { added.push(n); if (out.has(n)) back.push(n); }
                }
                return (what === 'back' ? back : added.sort()).join(' ');
            };
            // the card of an external module as its rules (all but those named in `others`) want it
            const cardOf = (others = '') => {
                const n = rulesNow().split(' ').filter((r) => r && !others.split(' ').includes(r)).length;
                return n ? `Active, ${n} files, Hot Unload` : 'Inactive, no files, Hot Load';
            };
            // a tap on the hot button; right before the first command that `at` matches the list is drawn anew, and the
            // button of the new card is tapped as well if it says `want` (a button that is still busy: once it is not).
            // `then` is the p.before from there on. What the new button said
            const tapBeside = async (p, id, at, want, then = null) => {
                let said = 'not drawn', second;
                p.before = (c) => {
                    if (!at.test(c)) return;
                    p.before = then;
                    second = p.redraw().then(async () => {
                        if (/busy/.test(p.look(id))) await first;
                        said = p.look(id).split(', ')[2];
                        if (said === want) await p.hot(id);
                    });
                };
                const first = p.hot(id);
                await first;
                await second;
                p.before = null;
                return said;
            };
            // the next Hot Load brings the rules back, each once and without a message
            const nextLoad = async (is, p, want, others = '') => {
                set('calls');
                p.toasts.length = 0;
                await p.hot('ext');
                is('rules after the next Hot Load', rulesNow(), `${want} ${others}`.trim());
                is('rules added by it', asked(), want);
                is('messages of it', quiet(p), '');
                is('card after it', p.look('ext'), cardOf(others));
            };

            for (const [which, gone, left] of [['first file is', ['a'], 'b@10123 b@10456 c'], ['middle file is', ['b@10123'], 'a b@10456 c'],
                ['first and middle files are', ['a', 'b@10456'], 'b@10123 c']])
                await row(`Hot Load of an external module whose ${which} missing brings the others back with one tap`, async (is) => {
                    external('ext', ['a', 'b@10123', 'b@10456', 'c']);
                    const p = await openPage();
                    await p.hot('ext');
                    for (const f of gone) fs.rmSync(`${mods}/ext/files/${f}`);
                    await p.hot('ext');
                    is('rules', rulesNow(), left);
                    is('messages', `${p.toasts.length} ${says(p, /errno 2\b/)}`, '1 said');
                    is('card', p.look('ext'), cardOf());
                    for (const f of gone) put(`${mods}/ext/files/${f}`);
                    await rest(p, 'ext');
                    is('rules with the files back', rulesNow(), 'a b@10123 b@10456 c');
                });
            await row('Hot Load of an external module with two refused rules shows the first error, once', async (is) => {
                external('ext', ['a', 'b', 'c', 'd']);
                const p = await openPage();
                await p.hot('ext');
                set('refuse', '/system/etc/b 20\n/system/etc/c 12');
                await p.hot('ext');
                is('rules', rulesNow(), 'a d');
                is('messages', `${p.toasts.length} ${says(p, /errno 20\b/)}`, '1 said');
                set('refuse');
                await rest(p, 'ext');
                is('rules once nothing is refused', rulesNow(), 'a b c d');
            });
            await row('Hot Load of an external module with a rule that is refused without a word: an error, the others are back', async (is) => {
                external('ext', ['a', 'b', 'c']);
                const p = await openPage();
                await p.hot('ext');
                set('refuse', '/system/etc/b 7');
                await p.hot('ext');
                is('rules', rulesNow(), 'a c');
                is('messages', `${p.toasts.length} ${says(p, /^Error: ./)}`, '1 said');
                set('refuse');
                await rest(p, 'ext');
                is('rules once nothing is refused', rulesNow(), 'a b c');
            });
            await row('Hot Load of an external module with a rule refused without a word before one refused with a message: not only the second is told', async (is) => {
                external('ext', ['a', 'b', 'c', 'd']);
                const p = await openPage();
                await p.hot('ext');
                set('refuse', '/system/etc/b 7\n/system/etc/c 12');
                await p.hot('ext');
                is('rules', rulesNow(), 'a d');
                is('messages', p.toasts.length, 1);
                is('only the second error', /^Error: nm: the driver refused the request: errno 12$/.test(p.toasts[0]), false);
                set('refuse');
                await rest(p, 'ext');
                is('rules once nothing is refused', rulesNow(), 'a b c d');
            });
            await row('Hot Load of an external module with a missing file, again after a Hot Unload: the same rules, each tried once', async (is) => {
                external('ext', ['a', 'b', 'c']);
                const p = await openPage();
                await p.hot('ext');
                fs.rmSync(`${mods}/ext/files/a`);
                await p.hot('ext');
                is('rules', rulesNow(), 'b c');
                await rest(p, 'ext');
                is('rules again', rulesNow(), 'b c');
                put(`${mods}/ext/files/a`);
                await p.refresh();
                await p.hot('ext');
                is('rules after Hot Unload', rulesNow(), '');
                await nextLoad(is, p, 'a b c');
            });
            await row('a rule that came back beside a refused one is not saved any more: gone since, it stays away', async (is) => {
                external('ext', ['a', 'b', 'c']);
                const p = await openPage();
                await p.hot('ext');
                set('refuse', '/system/etc/a 20');
                await p.hot('ext');
                is('rules', rulesNow(), 'b c');
                set('rules', fs.readFileSync(`${state}/rules`, 'utf8').split('\n').filter((l) => l && !l.startsWith('/system/etc/b\t')).join('\n'));
                set('refuse');
                await rest(p, 'ext');
                is('rules without the one that is gone', rulesNow(), 'a c');
            });
            await row('Hot Load of an external module with a missing file and Safe Mode turned on later: none is tried after that', async (is) => {
                external('ext', ['a', 'b', 'c', 'd']);
                const p = await openPage();
                await p.hot('ext');
                fs.rmSync(`${mods}/ext/files/a`);
                let after = 0;
                p.before = (c) => { if (rule('c').test(c)) put(safe); if (rule('d').test(c)) after++; };
                await p.hot('ext');
                p.before = null;
                is('rules', rulesNow(), 'b');
                is('rules tried after Safe Mode refused one', after, 0);
                is('messages that say so', p.toasts.filter((t) => /Safe Mode is on/i.test(t)).length, 1);
                fs.rmSync(safe, { force: true });
                put(`${mods}/ext/files/a`);
                await rest(p, 'ext');
                is('rules once Safe Mode is off', rulesNow(), 'a b c d');
            });
            for (const [when, at] of [['after its first rule', 'b'], ['before its last rule', 'e']])
                await row(`Hot Unload tapped while a Hot Load of the same external module still runs, ${when}: all stays out`, async (is) => {
                    external('ext', ['a', 'b', 'c', 'd', 'e', 'f']);
                    external('other', ['z']);
                    const p = await openPage();
                    await p.hot('ext');
                    set('calls');
                    is('button of the new card', await tapBeside(p, 'ext', rule(at), 'Hot Unload'), 'Hot Unload');
                    is('rules', rulesNow(), 'z');
                    is('rules that came back', asked('back'), '');
                    is('card', p.look('ext'), 'Inactive, no files, Hot Load');
                    await nextLoad(is, p, 'a b c d e f', 'z');
                });
            // the rule on its way may still get in, as it was sent before the tap; the card shows it then
            await row('Hot Unload that is over before the rule a Hot Load is just adding: the load stops there, no rule is lost', async (is) => {
                external('ext', ['a', 'b', 'c', 'd', 'e', 'f']);
                const p = await openPage();
                await p.hot('ext');
                set('calls');
                p.slow = rule('c');
                is('button of the new card', await tapBeside(p, 'ext', rule('c'), 'Hot Unload'), 'Hot Unload');
                p.slow = null;
                is('rules but the one on its way', rulesNow().replace(/^c$/, ''), '');
                is('rules that came back', asked('back'), '');
                is('card', p.look('ext'), cardOf());
                await p.refresh();
                if (rulesNow()) await p.hot('ext');
                is('rules after the next Hot Unload', rulesNow(), '');
                await nextLoad(is, p, 'a b c d e f');
            });
            await row('Hot Unload that fails half way while a Hot Load still runs: what it took out stays out, no rule is lost', async (is) => {
                external('ext', ['a', 'b', 'c', 'd', 'e', 'f']);
                const p = await openPage();
                await p.hot('ext');
                set('keep', '/system/etc/b 5');
                set('calls');
                is('button of the new card', await tapBeside(p, 'ext', rule('c'), 'Hot Unload'), 'Hot Unload');
                is('rules that came back', asked('back'), '');
                is('first two rules', rulesNow().split(' ').filter((r) => /[ab]/.test(r)).join(' '), 'b');
                is('message', says(p, /errno 5\b/), 'said');
                is('card', p.look('ext'), cardOf());
                set('keep');
                await p.refresh();
                await p.hot('ext');
                is('rules after the next Hot Unload', rulesNow(), '');
                await nextLoad(is, p, 'a b c d e f');
            });

            // what stays as it is
            for (const [when, at] of [['at its last rule', rule('d')], ['after its last rule', /\bmodule list\b.*--only=/]])
                await row(`Hot Unload tapped while a Hot Load of the same external module ends, ${when}: all stays out`, async (is) => {
                    external('ext', ['a', 'b', 'c', 'd']);
                    const p = await openPage();
                    await p.hot('ext');
                    set('calls');
                    is('button of the new card', await tapBeside(p, 'ext', at, 'Hot Unload'), 'Hot Unload');
                    is('rules', rulesNow(), '');
                    is('rules that came back', asked('back'), '');
                    is('card', p.look('ext'), 'Inactive, no files, Hot Load');
                    await nextLoad(is, p, 'a b c d');
                });
            // the load may have ended at the refused rule: the new card has nothing to unload then
            for (const [which, file, at] of [['refused before', 'a', 'd'], ['refused in the same moment', 'c', 'c']])
                await row(`Hot Unload tapped beside a Hot Load of an external module, a rule ${which}: all stays out and saved`, async (is) => {
                    external('ext', ['a', 'b', 'c', 'd', 'e', 'f']);
                    const p = await openPage();
                    await p.hot('ext');
                    fs.rmSync(`${mods}/ext/files/${file}`);
                    set('calls');
                    await tapBeside(p, 'ext', rule(at), 'Hot Unload');
                    is('rules', rulesNow(), '');
                    is('rules that came back', asked('back'), '');
                    if (file === 'a') is('messages', `${p.toasts.length} ${says(p, /errno 2\b/)}`, '1 said');
                    is('card', p.look('ext'), 'Inactive, no files, Hot Load');
                    put(`${mods}/ext/files/${file}`);
                    await nextLoad(is, p, 'a b c d e f');
                });
            await row('Hot Unload that cannot read the rules while a Hot Load still runs: an error, no rule is lost', async (is) => {
                external('ext', ['a', 'b', 'c', 'd']);
                const p = await openPage();
                await p.hot('ext');
                const gone = `${state}/gone`;
                await tapBeside(p, 'ext', rule('b'), 'Hot Unload', (c) => { if (/\brule list\b/.test(c)) put(gone); else fs.rmSync(gone, { force: true }); });
                is('messages', `${p.toasts.length} ${says(p, /errno 19\b/)}`, '1 said');
                is('card', p.look('ext'), cardOf());
                await p.refresh();
                await p.hot('ext');
                is('rules after the next Hot Unload', rulesNow(), '');
                await nextLoad(is, p, 'a b c d');
            });
            await row('Hot Unload of an external module whose rules are gone already: an error, and nothing is saved that a Hot Load could bring back', async (is) => {
                external('ext', ['a', 'b']);
                external('other', ['z']);
                const p = await openPage();
                set('rules', fs.readFileSync(`${state}/rules`, 'utf8').split('\n').filter((l) => /etc\/z\t/.test(l)).join('\n'));
                await p.hot('ext');
                is('messages', `${p.toasts.length} ${says(p, /^Error: ./)}`, '1 said');
                is('card', p.look('ext'), 'Inactive, no files, Hot Load');
                await p.hot('ext');
                is('messages after a Hot Load', p.toasts.length, 2);
                await p.refresh();
                is('card after a refresh', p.look('ext'), 'no card');
                is('rules', rulesNow(), 'z');
            });
            await row('Hot Unload of an external module whose rules are gone already keeps a rule that was refused before', async (is) => {
                external('ext', ['a', 'b']);
                const p = await openPage();
                await p.hot('ext');
                set('refuse', '/system/etc/b 20');
                await p.hot('ext');
                is('rules', rulesNow(), 'a');
                set('rules');
                set('refuse');
                await p.hot('ext');
                is('card', p.look('ext'), 'Inactive, no files, Hot Load');
                await nextLoad(is, p, 'b');
            });
            await row('two Hot Unloads of the same external module side by side: all is out, and saved once', async (is) => {
                external('ext', ['a', 'b', 'c', 'd', 'e']);
                const p = await openPage();
                is('button of the new card', await tapBeside(p, 'ext', rule('c'), 'Hot Unload'), 'Hot Unload');
                is('rules', rulesNow(), '');
                is('card', p.look('ext'), 'Inactive, no files, Hot Load');
                await nextLoad(is, p, 'a b c d e');
            });
            await row('the list refreshed at the first rule of a Hot Load keeps the card, and a second Hot Load beside the first does no harm', async (is) => {
                external('ext', ['a', 'b', 'c', 'd']);
                const p = await openPage();
                await p.hot('ext');
                const said = await tapBeside(p, 'ext', rule('a'), 'Hot Load');
                is('card there', said !== undefined && said !== 'not drawn', true);
                is('rules', rulesNow(), 'a b c d');
                is('messages', quiet(p), '');
                is('card', p.look('ext'), 'Active, 4 files, Hot Unload');
                await p.hot('ext');
                is('rules after Hot Unload', rulesNow(), '');
                await nextLoad(is, p, 'a b c d');
            });
            await row('Hot Load of one external module and Hot Unload of another in the same moment', async (is) => {
                external('ext', ['a', 'b', 'c']);
                external('other', ['x', 'y', 'z']);
                const p = await openPage();
                await p.hot('ext');
                for (const [rules, ...cards] of [['a b c', 'Active, 3 files, Hot Unload', 'Inactive, no files, Hot Load'], ['x y z', 'Inactive, no files, Hot Load', 'Active, 3 files, Hot Unload']]) {
                    await Promise.all([p.hot('ext'), p.hot('other')]);
                    is('rules', rulesNow(), rules);
                    is('cards', `${p.look('ext')}; ${p.look('other')}`, cards.join('; '));
                }
                is('messages', quiet(p), '');
            });
            await row('Hot Unload and Hot Load of an external module send no command more than they need', async (is) => {
                external('ext', ['a', 'b@10123', 'c']);
                const p = await openPage();
                let sent = 0;
                p.before = () => { sent++; };
                set('calls');
                await p.hot('ext');
                is('nm commands of Hot Unload', calls().join('; '), 'rule list --json --mod=ext; rule del /system/etc/a; rule del --uid 10123 /system/etc/b; rule del /system/etc/c; module list --json --only=ext');
                is('commands of Hot Unload', sent, 5);
                sent = 0;
                await nextLoad(is, p, 'a b@10123 c');
                is('commands of Hot Load', sent, 4);
            });
            for (const [when, at, left] of [['first', 'a', ''], ['last', 'd', 'a b c']])
                await row(`Safe Mode turned on right before the ${when} rule of a Hot Load of an external module`, async (is) => {
                    external('ext', ['a', 'b', 'c', 'd']);
                    const p = await openPage();
                    await p.hot('ext');
                    p.before = (c) => { if (rule(at).test(c)) put(safe); };
                    await p.hot('ext');
                    p.before = null;
                    is('rules', rulesNow(), left);
                    is('messages', `${p.toasts.length} ${says(p, /Safe Mode is on/i)}`, '1 said');
                    is('card', p.look('ext'), cardOf());
                    fs.rmSync(safe, { force: true });
                    await rest(p, 'ext');
                    is('rules once Safe Mode is off', rulesNow(), 'a b c d');
                });
            await row('Hot Load of an external module with a missing file and Safe Mode on for one rule only: none follows it', async (is) => {
                external('ext', ['a', 'b', 'c', 'd']);
                const p = await openPage();
                await p.hot('ext');
                fs.rmSync(`${mods}/ext/files/a`);
                p.before = (c) => { if (rule('b').test(c)) put(safe); else fs.rmSync(safe, { force: true }); };
                await p.hot('ext');
                p.before = null;
                is('rules', rulesNow(), '');
                fs.rmSync(safe, { force: true });
                put(`${mods}/ext/files/a`);
                await nextLoad(is, p, 'a b c d');
            });
            await row('Hot Unload of an external module while Safe Mode is on takes its files out and saves them', async (is) => {
                external('ext', ['a', 'b']);
                const p = await openPage();
                put(safe);
                await p.hot('ext');
                is('unloaded', `${rulesNow()}|${p.look('ext')}|${quiet(p)}`, '|Inactive, no files, Hot Load|');
                fs.rmSync(safe);
                await nextLoad(is, p, 'a b');
            });
            await row('Hot Load of an external module with one rule, refused without a word: an error, and it stays saved', async (is) => {
                external('ext', ['a']);
                const p = await openPage();
                await p.hot('ext');
                set('refuse', '/system/etc/a 7');
                await p.hot('ext');
                is('refused', `${rulesNow()}|${p.look('ext')}|${p.toasts.length} ${says(p, /^Error: ./)}`, '|Inactive, no files, Hot Load|1 said');
                set('refuse');
                await nextLoad(is, p, 'a');
            });
            await row('Hot Load of an external module while no driver answers: one error, everything stays saved', async (is) => {
                external('ext', ['a', 'b', 'c']);
                const p = await openPage();
                await p.hot('ext');
                put(`${state}/gone`);
                await p.hot('ext');
                is('without a driver', `${rulesNow()}|${p.look('ext')}|${p.toasts.length} ${says(p, /errno 19\b/)}`, '|Inactive, no files, Hot Load|1 said');
                fs.rmSync(`${state}/gone`);
                await nextLoad(is, p, 'a b c');
            });
            await row('the page opened again after a Hot Load of an external module in part: what is in goes out and in as before', async (is) => {
                external('ext', ['a', 'b', 'c']);
                const old = await openPage();
                await old.hot('ext');
                set('refuse', '/system/etc/c 20');
                await old.hot('ext');
                const p = await openPage();
                is('card', p.look('ext'), 'Active, 2 files, Hot Unload');
                await p.hot('ext');
                is('unloaded', `${rulesNow()}|${p.look('ext')}|${quiet(p)}`, '|Inactive, no files, Hot Load|');
                await nextLoad(is, p, 'a b');
            });

            // --- what the page takes for the result of a load or unload. nm writes names of files into its messages, and a module can
            // link to a folder that an app writes in: a link there that leads to itself is named in full, whatever its name is. The
            // real nm with the fake driver (tests/nm_fake_driver.c), the page and a real sh; the rows have names of their own, as below
            const top = path.join(path.dirname(path.resolve(process.argv[2])), '..', '..'), real = `${root}/nm-real`, app = `${root}/app`, kept = `${root}/driver`;
            const cc = ['cc', 'gcc', 'clang'].find((c) => !spawnSync(c, ['--version']).error), hasEtc = fs.existsSync('/etc');
            const built = cc && hasEtc && spawnSync('sh', ['-c', `"$1" -std=gnu11 -w -Dsyscall=nm_test_syscall -Dmain=nm_main -DNM_DEFAULT_TARGETS='"etc"' "-DNM_MODULES_DIR=\\"$2\\"" -c "$3/userspace/src/nm.c" -o "$4.o" &&
                "$1" -std=gnu11 -w "$3/tests/nm_fake_driver.c" "$4.o" -o "$4"`, 'sh', cc, mods, top, real], { encoding: 'utf8' });
            if (!built) console.log('row-skip result of nm module load and unload in the page (no C compiler or no /etc)');
            else if (built.status) console.log(`row-bad result of nm module load and unload in the page: nm does not build: ${built.stderr.replace(/\n/g, ' ')}`);
            else {
                const wordy = (command, n) => [`nm_${command}_status=${n}`, `x\nnm_${command}_status=${n}`, `\nnm_${command}_status=${n}\n`, `nm_${command}_status=${n} x`, `nm_${command}_status=${n}\n\n.`];
                // a phone with the module alpha, its one file and its link to the folder of an app, who has made these links there
                const phone = async ({ names = [], on = true, loaded = false, nm = null, env = {} }) => {
                    for (const k of Object.keys(process.env)) if (/^NM_FAKE_/.test(k)) delete process.env[k];
                    spawnSync('rm', ['-rf', app, kept, `${mods}/alpha`]);
                    for (const d of [app, kept, `${mods}/alpha/etc`]) fs.mkdirSync(d, { recursive: true });
                    put(`${mods}/alpha/module.prop`, 'id=alpha\n');
                    put(`${mods}/alpha/etc/nm-font`, 'x');
                    fs.symlinkSync(app, `${mods}/alpha/etc/nm-shared`);
                    if (!on) put(`${mods}/alpha/disable`);
                    process.env.NM_FAKE_STATE = kept;
                    if (loaded && spawnSync(real, ['module', 'load', `${mods}/alpha`]).status) throw new Error('the module is not loaded');
                    for (const n of names) fs.symlinkSync(n, `${app}/${n}`);
                    fs.rmSync(`${mods}/nomount/bin/nm`);
                    if (nm) put(`${mods}/nomount/bin/nm`, nm); else fs.copyFileSync(real, `${mods}/nomount/bin/nm`);
                    fs.chmodSync(`${mods}/nomount/bin/nm`, 0o755);
                    const p = await openPage();
                    Object.assign(process.env, env);
                    return p;
                };
                // "<rules that the driver has> | <what the card shows> | <next boot> | <message>"
                const after = (p) => [fs.existsSync(`${kept}/rules`) && fs.readFileSync(`${kept}/rules`, 'utf8') ? 'injected' : 'not injected', p.look('alpha'),
                    marked('alpha') ? 'left out at boot' : 'loaded at boot', p.toasts.length ? (/^Error: ./.test(p.toasts[0]) ? 'error' : p.toasts[0]) : 'no error'].join(' | ');
                const result = async (name, run) => {
                    const bad = [], is = (what, got, want) => { if (got !== want) bad.push(`${what}: ${JSON.stringify(got)}, want ${JSON.stringify(want)}`); };
                    await row(name, async () => { try { await run(is); } catch (e) { bad.push(e.stack); } });
                    console.log(bad.length ? `row-bad ${name}: ${bad.join('; ').replace(/\n/g, ' ')}` : `row-ok ${name}`);
                };
                const ON = 'injected | Active, 1 files, Hot Unload, on | loaded at boot | ', OFF = 'not injected | Disabled, no files, Hot Load, off | left out at boot | ',
                    OUT = 'not injected | Inactive, no files, Hot Load, on | loaded at boot | ';
                const ADD = { NM_FAKE_ADD_FAIL: '/etc/nm-font:28' }, DEL = { NM_FAKE_DEL_FAIL: '/etc/nm-font:5' };
                const loads = async (is, names, what = '') => {
                    let p = await phone({ names, on: false });
                    await p.flip('alpha'); is(`switched on${what}`, after(p), `${ON}no error`);
                    p = await phone({ names });
                    await p.hot('alpha'); is(`Hot Load${what}`, after(p), `${ON}no error`);
                };
                const unloads = async (is, names, what = '') => {
                    let p = await phone({ names, loaded: true });
                    await p.flip('alpha'); is(`switched off${what}`, after(p), `${OFF}no error`);
                    p = await phone({ names, loaded: true });
                    await p.hot('alpha'); is(`Hot Unload${what}`, after(p), `${OUT}no error`);
                };
                // a load or unload that does not work: an error, and the switch is where it was. says: what nm said of it
                const fails = async (is, more, what, says) => {
                    const load = more.load, moves = load ? [['switched on', 'flip', false], ['Hot Load', 'hot', true]] : [['switched off', 'flip', true], ['Hot Unload', 'hot', true]];
                    for (const [move, tap, on] of moves) {
                        const p = await phone({ ...more, on, loaded: !load });
                        await p[tap]('alpha');
                        is(`${move}${what}`, after(p), `${load ? (on ? OUT : OFF) : ON}error`);
                        if (says) is(`${move}${what}: the message`, p.toasts.length === 1 && says.test(p.toasts[0]) ? 'said' : JSON.stringify(p.toasts), 'said');
                    }
                };
                await result('a load that works shows no error when the name of a file says nm_load_status=1', (is) => loads(is, wordy('load', 1)));
                await result('an unload that works shows no error when the name of a file says nm_unload_status=1', (is) => unloads(is, wordy('unload', 1)));
                await result('a load that the driver refuses is an error when the name of a file says nm_load_status=0',
                    (is) => fails(is, { load: true, names: wordy('load', 0), env: ADD }, '', /errno 28\b/));
                await result('an unload that the driver refuses is an error when the name of a file says nm_unload_status=0',
                    (is) => fails(is, { names: wordy('unload', 0), env: DEL }, '', /errno 5\b/));
                await result('an app makes the load of a module leave out folders in folders, with names nm_load_status=0: an error, and the own files are injected', async (is) => {
                    for (const [move, tap, on, want] of [['switched on', 'flip', false, 'injected | Loaded, 1 files, Hot Unload, off | left out at boot | '], ['Hot Load', 'hot', true, ON]]) {
                        const p = await phone({ names: wordy('load', 0), on }), home = process.cwd(), name = 'd'.repeat(200);
                        try { process.chdir(app); for (let i = 0; i < 24; i++) { fs.mkdirSync(name); process.chdir(name); } } finally { process.chdir(home); }
                        // deeper than a path can be, and nm ends there: what it comes to first is a matter of the filesystem, so try until that is a link
                        for (let i = 0, first = false; !first; i++) {
                            if (i === 40) throw new Error('nm always comes to the deep folder first');
                            fs.renameSync(`${app}/${i ? i - 1 : name}`, `${app}/${i}`);
                            for (const n of wordy('load', 0)) { fs.unlinkSync(`${app}/${n}`); fs.symlinkSync(n, `${app}/${n}`); }
                            const r = spawnSync(real, ['module', 'load', `${mods}/alpha`], { encoding: 'utf8' });
                            if (!/errno 36\n/.test(r.stderr)) throw new Error(`nm said: ${r.stderr}`);
                            first = /nm_load_status=0/.test(r.stderr);
                        }
                        fs.rmSync(kept, { recursive: true }); fs.mkdirSync(kept);
                        await p[tap]('alpha');
                        is(move, after(p), `${want}error`);
                        spawnSync('rm', ['-rf', app]);
                    }
                });
                // folders with more links to each other than nm follows, made after the load: the unload leaves them out and every rule goes
                await result('an app makes the unload of a module leave out links between folders: no error when every rule is gone, and the module is off; the error of nm when one is left', async (is) => {
                    for (const [move, tap, want, env] of [['switched off', 'flip', `${OFF}no error`], ['Hot Unload', 'hot', `${OUT}no error`], ['switched off, refused', 'flip', `${ON}error`, DEL]]) {
                        const p = await phone({ loaded: true, env }), name = 'n'.repeat(196);
                        fs.mkdirSync(`${app}/big`);
                        for (let i = 1000; i < 1150; i++) put(`${app}/big/${name}${i}`);
                        for (let i = 10; i < 70; i++) fs.symlinkSync('big', `${app}/l${i}`);
                        const r = spawnSync(real, ['module', 'load', `${mods}/alpha`], { encoding: 'utf8', env: { ...process.env, NM_FAKE_STATE: undefined } });
                        if (!/errno 7\n/.test(r.stderr)) throw new Error(`nm said: ${r.stderr}`);
                        await p[tap]('alpha');
                        is(move, after(p), want);
                        if (env) is(`${move}: the message`, p.toasts.length === 1 && /errno 5\b/.test(p.toasts[0]) ? 'said' : JSON.stringify(p.toasts), 'said');
                    }
                });
                // nm is killed once it has written its messages, before its own line: what the real one says without that line. Its work is not done
                const KILLED = `#!/bin/sh\ncase "$1 $2" in\n"module load"|"module unload")\n    rm -rf '${kept}.lost'; cp -R '${kept}' '${kept}.lost'\n    NM_FAKE_STATE='${kept}.lost' '${real}' "$@" 2> '${root}/said'\n    sed '$d' '${root}/said' >&2; kill -9 $$ ;;\nesac\nexec '${real}' "$@"\n`;
                await result('an nm that is killed before its own line is an error when the name of a file says that it worked', async (is) => {
                    for (const name of [wordy('load', 0)[0], wordy('load', 0)[1]]) await fails(is, { load: true, names: [name], nm: KILLED }, `, ${JSON.stringify(name)}`);
                    for (const name of [wordy('unload', 0)[0], wordy('unload', 0)[1]]) await fails(is, { names: [name], nm: KILLED }, `, ${JSON.stringify(name)}`);
                });

                // --- what stays as it is
                await result('a load and an unload with usual names, or a name that says what nm says: no error when it works, the error of nm when it does not', async (is) => {
                    for (const [what, l, u, lf, uf] of [[', usual names', ['loop'], ['loop'], ['loop'], ['loop']], [', names that agree', wordy('load', 0), wordy('unload', 0), wordy('load', 1), wordy('unload', 1)],
                        [', names of the other command', wordy('unload', 1), wordy('load', 1), wordy('unload', 0), wordy('load', 0)]]) {
                        await loads(is, l, what);
                        await unloads(is, u, what);
                        await fails(is, { load: true, names: lf, env: ADD }, what, /errno 28\b/);
                        await fails(is, { names: uf, env: DEL }, what, /errno 5\b/);
                    }
                });
                await result('a load that fails is no Safe Mode when the name of a file says so', (is) => fails(is,
                    { load: true, names: ['Safe Mode is on', '\nSafe Mode is on\n', '\n\nSafe Mode is on'], env: ADD }, '', /errno 28\b/));
                await result('an nm that is killed, or ends without a word, is an error whatever its exit code is', async (is) => {
                    for (const [what, end] of [['killed', 'kill -9 $$'], ['exit code 0', 'exit 0'], ['exit code 1', 'exit 1'], ['exit code 127', 'exit 127']]) {
                        const nm = `#!/bin/sh\ncase "$1 $2" in "module load"|"module unload") ${end} ;; esac\nexec '${real}' "$@"\n`;
                        await fails(is, { load: true, nm }, `, ${what}`);
                        await fails(is, { nm }, `, ${what}`);
                    }
                });
                await result('two taps in the same moment on two modules, one that loads and one that is refused: each has its own result', async (is) => {
                    const p = await phone({ env: { NM_FAKE_ADD_FAIL: '/etc/nm-beta:28' } });
                    fs.mkdirSync(`${mods}/beta/etc`, { recursive: true });
                    put(`${mods}/beta/module.prop`, 'id=beta\n');
                    put(`${mods}/beta/etc/nm-beta`, 'x');
                    await p.refresh();
                    await Promise.all([p.hot('alpha'), p.hot('beta')]);
                    is('alpha', p.look('alpha'), 'Active, 1 files, Hot Unload, on');
                    is('beta', p.look('beta'), 'Inactive, no files, Hot Load, on');
                    is('message', p.toasts.length === 1 && /errno 28\b/.test(p.toasts[0]) ? 'said' : JSON.stringify(p.toasts), 'said');
                });
                await result('a command of the page gets the output, the messages and the exit code as they are', async (is) => {
                    const p = await phone({});
                    for (const [command, want] of [['echo nm_load_status=1; echo nm_unload_status=1 >&2', [0, 'nm_load_status=1', 'nm_unload_status=1']],
                        ["printf 'a\\n\\nb\\n'; printf 'c\\nnm_load_status=0\\n' >&2; (exit 3)", [3, 'a\n\nb', 'c\nnm_load_status=0']], ['true', [0, '', '']], ['(exit 137)', [137, '', '']]]) {
                        const r = await p.exec(command);
                        is(command, JSON.stringify([r.errno, r.stdout, r.stderr]), JSON.stringify(want));
                    }
                });
            }
            for (const k of Object.keys(process.env)) if (/^NM_FAKE_/.test(k)) delete process.env[k];
        } finally { fs.rmSync(root, { recursive: true, force: true }); }

        // a text of the page is in every language; two older ones are only in English so far
        const locales = path.join(path.dirname(process.argv[2]), 'locales'), used = [...new Set([...src.matchAll(/translate\('([A-Za-z0-9_]+)'/g)].map((m) => m[1]))];
        for (const f of fs.readdirSync(locales)) {
            const texts = JSON.parse(fs.readFileSync(path.join(locales, f), 'utf8'));
            for (const k of used) if (!(k in texts) && !['loading', 'save_failed'].includes(k)) fail(`text of the page: ${k} missing from locales/${f}`);
        }
    }

    // colour picker: a typed colour sets the lightness the sliders use
    {
        const els = {}, elem = () => ({ style: {}, classList: { add() {}, remove() {} }, closest: () => null, replaceChildren() {}, appendChild() {} });
        const doc = { createElement: elem, querySelector: (q) => (q === '#setting-material input' ? els.mat ||= elem() : null),
            getElementById: (id) => (/color|adv/.test(id) ? els[id] ||= elem() : null) };
        const picked = new Function('document', 'localStorage', 'applyAppearance', 'renderThemePicker', 'nmPush', 'nmDialogClosers', 'FILES',
            "let optionsInitialized, isMaterial = false, useExpressivePalette = true, customColor = '#ff0000';\n" + extract('hexToHSL') + '\n' +
            pick(/const hslToHex = [\s\S]*?\n};\n/) + extract('initOptionsUI') + '\ninitOptionsUI();\nreturn () => customColor;')(
            doc, { setItem() {} }, () => {}, () => {}, () => {}, {}, {});
        els['btn-adv-color-open'].onclick();
        els['adv-hex-input'].oninput({ target: { value: '800000' } });
        els['adv-slider-h'].value = 120;
        els['adv-slider-h'].oninput();
        if (picked() !== '#008000') fail(`colour picker, #800000 typed and hue moved to 120: ${picked()}, want #008000`);
    }

    // the start-up locale: a saved choice is used as saved (ar-dz included), else the browser language
    const lm = src.match(/await setAppLocale\((.+), false\);/);
    if (!lm) fail('start-up setAppLocale call not found');
    else {
        const pickLocale = (saved, lang) => new Function('localStorage', 'navigator', 'return ' + lm[1])(
            { getItem: (k) => (k === 'nm_locale' ? saved : null) }, { language: lang });
        if (pickLocale('ar-dz', 'de-DE') !== 'ar-dz') fail(`saved ar-dz starts as ${pickLocale('ar-dz', 'de-DE')}`);
        if (pickLocale(null, 'de-DE') !== 'de') fail(`browser de-DE starts as ${pickLocale(null, 'de-DE')}`);
        if (pickLocale(null, undefined) !== 'en') fail(`no saved or browser locale starts as ${pickLocale(null, undefined)}`);
    }

    // ------------------------------------------------------------------------------------------------------------
    // The app picker and the exclusion list, as the user sees them: the real index.html and index.js in a small stand-in
    // for the page, every command run by sh in a folder of its own, and each row looks at what is excluded in the driver
    // (nm uid list), saved in the file, shown as a card and said in a message. The clock is the page's own: a timer runs
    // when nothing else is left to do, so no row waits and none depends on the speed of the machine.
    {
        const vm = require('vm');
        const webroot = path.dirname(path.resolve(process.argv[2]));
        const T = fs.mkdtempSync(path.join(os.tmpdir(), 'nm-picker-'));
        const at = (...p) => path.join(T, ...p);
        const FILE = at('adb/nomount/.exclusion_list.json');
        fs.mkdirSync(at('adb/modules/nomount/bin'), { recursive: true });
        fs.mkdirSync(at('bin'));

        // nm: a uid that is there already is refused with EEXIST, one that is not there with ENOENT; nm goes on with the
        // next uid, names the first errno and ends with 1; a uid it cannot parse refuses the whole call before the first.
        // nm.refuse holds uids the driver has no memory for, nm.dead stands for a driver that was unloaded; isolated is what the
        // driver says to block_isolated: 0, 1, refused (it does not know the question: EINVAL) or silent (no text, no error)
        fs.writeFileSync(at('adb/modules/nomount/bin/nm'), `#!/bin/sh
D=$T/driver; rc=0; err=
echo "$*" >> "$T/nm.log"
if [ -e "$T/nm.dead" ]; then
    [ "$1 $2" = "uid list" ] && printf '[\\n\\n]\\n'
    echo "nm: no NoMount driver answered: errno 19" >&2; exit 1
fi
holds() { while read -r x; do [ "$x" = "$2" ] && return 0; done < "$1"; return 1; }
refuse() { rc=1; [ -n "$err" ] || err=$1; }
case "$1 $2" in
"uid add"|"uid del")
    op=$2; shift 2
    [ $# -gt 0 ] || { echo "nm: no uid given" >&2; exit 1; }
    for u; do case $u in ''|*[!0-9]*) echo "nm: invalid uid value" >&2; exit 1 ;; esac; done
    for u; do
        if [ $op = add ]; then
            if holds "$D" "$u"; then refuse 17; elif holds "$T/nm.refuse" "$u"; then refuse 12; else echo "$u" >> "$D"; fi
        elif holds "$D" "$u"; then
            while read -r x; do [ "$x" = "$u" ] || echo "$x"; done < "$D" > "$D.new"; mv "$D.new" "$D"
        else refuse 2; fi
    done ;;
"uid list") sep=; echo "["; while read -r x; do printf '%s  %s' "$sep" "$x"; sep=',
'; done < "$D"; printf '\\n]\\n' ;;
"uid clear"|"clear all") : > "$D" ;;
"uid block_isolated")
    read -r iso < "$T/isolated"
    case \${3-}:$iso in
    *:refused) refuse 22 ;;
    on:*|1:*) echo 1 > "$T/isolated" ;;
    off:*|0:*) echo 0 > "$T/isolated" ;;
    :silent) ;;
    :*) echo "$iso" ;;
    *) echo "nm: block_isolated takes on/1 or off/0" >&2; exit 1 ;;
    esac ;;
"module list") echo '{"mods":[]}' ;;
"version ") echo test ;;
esac
[ $rc = 0 ] || echo "nm: the driver refused the request: errno $err" >&2
exit $rc
`, { mode: 0o755 });

        // pm (PackageManagerShellCommand.runListPackages): one filter, matched anywhere in the name, more names are ignored;
        // without --user the uids of all users in one line; a user that does not exist has no packages and is no error; an
        // option it does not know and a --user without a number are refused on stdout. Options behind the name are ignored.
        // "packages" holds lines "user package uid"; pm.mode is how it fails
        fs.writeFileSync(at('bin/pm'), `#!/bin/sh
echo "$*" >> "$T/pm.log"
read -r mode < "$T/pm.mode"
case $mode in
gone) echo "pm: inaccessible or not found" >&2; exit 127 ;;
stopped) echo "cmd: Can't find service: package" >&2; exit 20 ;;
silent) exit 0 ;;
esac
if [ "$1 $2" = "list users" ]; then
    echo "Users:"; while read -r u name; do printf '\\tUserInfo{%s:%s:c13} running\\n' "$u" "$name"; done < "$T/users"; exit 0
fi
[ "$1 $2" = "list packages" ] || exit 1
shift 2
show= user=all
bad() { echo "Error: $1"; exit 255; }
while [ $# -gt 0 ]; do
    case $1 in
    -U) [ $mode = old ] && bad "Unknown option: -U"; show=1 ;;
    --user)
        [ $# -gt 1 ] || bad 'java.lang.IllegalArgumentException: Argument expected after "--user"'
        user=$2; shift
        case $user in all) ;; current|cur) user=0 ;; ''|*[!0-9]*) bad "java.lang.IllegalArgumentException: Bad user number: $user" ;; esac ;;
    --) shift; break ;;
    -a|-l|-u) ;;
    -*) bad "Unknown option: $1" ;;
    *) break ;;
    esac
    shift
done
seen=" "
while read -r u p id; do
    case $p in *"\${1-}"*) ;; *) continue ;; esac
    if [ "$user" = all ]; then
        case $seen in *" $p "*) continue ;; esac
        seen="$seen$p "; id=
        while read -r u2 p2 id2; do [ "$p2" = "$p" ] && id=$id\${id:+,}$id2; done < "$T/packages"
    elif [ "$u" != "$user" ]; then continue; fi
    [ $mode = cut ] && id=
    if [ -z "$show" ]; then echo "package:$p"; elif [ $mode = nouid ]; then echo "package:$p"; else echo "package:$p uid:$id"; fi
done < "$T/packages"
exit 0
`, { mode: 0o755 });
        fs.writeFileSync(at('bin/cmd'), '#!/bin/sh\n[ "$1" = package ] && { shift; exec pm "$@"; }\nexit 20\n', { mode: 0o755 });

        // the disk: what a power cut leaves of the exclusions is what the last sync has seen. sync takes no notice of file
        // names, as in toybox; fsync writes the files it is given. mv notes in "cuts" whether the text that replaces the list
        // was on the disk by then ("whole") or not ("lost": the list is empty or full of zero bytes after a power cut)
        const SYNC = '#!/bin/sh\nrm -rf "$T/disk"; cp -R "$T/adb/nomount" "$T/disk"\n';
        const OTHER = '#!/bin/sh\nPATH=${PATH#*:}; export PATH; src=; dst=\nfor a; do case $a in -*) ;; *) src=$dst; dst=$a ;; esac; done\n';
        const MV = `${OTHER}case $dst in *exclusion_list.json) if cmp -s "$src" "$T/disk/\${src##*/}"; then echo whole; else echo lost; fi >> "$T/cuts" ;; esac\nexec mv "$@"\n`;
        const MV_FAILS = `${OTHER}case $dst in *exclusion_list.json) echo "mv: $dst: I/O error" >&2; exit 1 ;; esac\nexec mv "$@"\n`;
        fs.writeFileSync(at('bin/fsync'), '#!/bin/sh\nmkdir -p "$T/disk"; for f; do case $f in -*) ;; *) cp "$f" "$T/disk/" || exit 1 ;; esac; done\n', { mode: 0o755 });

        // --- the page
        const camel = (s) => s.replace(/-(\w)/g, (_, c) => c.toUpperCase());
        class Node {
            constructor(tag) {
                this.tagName = tag.toUpperCase(); this.children = []; this.parentElement = null; this.attrs = {}; this.text = null;
                this.dataset = new Proxy({}, { set: (o, k, v) => { o[k] = String(v); return true; } });
                this.className = ''; this.listeners = {}; this.id = ''; this.checked = false; this.scrollTop = 0;
                this.style = Object.defineProperties({}, { setProperty: { value(k, v) { this[k] = v; } }, removeProperty: { value(k) { delete this[k]; } } });
                const all = () => this.className.split(/\s+/).filter(Boolean), put = (a) => { this.className = [...new Set(a)].join(' '); };
                this.classList = { contains: (c) => all().includes(c), add: (...c) => put([...all(), ...c]), remove: (...c) => put(all().filter((x) => !c.includes(x))),
                    toggle: (c, on = !all().includes(c)) => { put(on ? [...all(), c] : all().filter((x) => x !== c)); return on; } };
                if (tag === 'input') {
                    let v = '';
                    Object.defineProperty(this, 'value', { get: () => (this.attrs.type === 'range' ? this.slider(v) : v), set: (x) => { v = String(x ?? ''); } });
                    this.placeholder = '';
                }
            }
            // a slider never holds what it cannot show: a browser puts the value between min and max and on a step, which is 1
            // unless the page says otherwise (HTML standard, input type=range); without a number it stands in the middle
            slider(v) {
                const { min = 0, max = 100, step = 1 } = this.attrs, low = Number(min), high = Number(max), by = step === 'any' ? 0 : Number(step) || 1;
                const n = Math.min(high, Math.max(low, v.trim() === '' || Number.isNaN(Number(v)) ? (low + high) / 2 : Number(v)));
                const on = by ? low + Math.round((n - low) / by) * by : n;
                return String(on > high ? on - by : on);
            }
            get childNodes() { return this.children; }
            get lastChild() { return this.children[this.children.length - 1] || null; }
            get textContent() { return this.text !== null ? this.text : this.children.map((c) => c.textContent).join(''); }
            set textContent(v) { this.replaceChildren(); this.text = String(v); }
            get innerHTML() { return ''; }
            set innerHTML(v) { this.replaceChildren(); }
            setAttribute(k, v) {
                this.attrs[k] = String(v);
                if (k === 'id' || k === 'placeholder') this[k] = String(v);
                else if (k === 'class') this.className = String(v);
                else if (k.startsWith('data-')) this.dataset[camel(k.slice(5))] = v;
            }
            getAttribute(k) { return this.attrs[k] ?? null; }
            hasAttribute(k) { return k in this.attrs; }
            appendChild(c) {
                if (c.tagName === '#FRAG') { for (const x of [...c.children]) this.appendChild(x); return c; }
                c.remove(); c.parentElement = this; this.text = null; this.children.push(c); return c;
            }
            append(...n) { n.forEach((c) => this.appendChild(c)); }
            replaceChildren(...n) { for (const c of this.children) c.parentElement = null; this.children = []; this.text = null; this.append(...n); }
            remove() { if (this.parentElement) { this.parentElement.children = this.parentElement.children.filter((c) => c !== this); this.parentElement = null; } }
            get isConnected() { let n = this; while (n.parentElement) n = n.parentElement; return n.tagName === '#DOCUMENT'; }
            contains(n) { for (; n; n = n.parentElement) if (n === this) return true; return false; }
            is(sel) {
                const m = sel.match(/^([\w-]*)((?:[#.][\w-]+|\[[\w-]+(?:="[^"]*")?\])*)$/);
                if (!m) throw new Error(`the page stand-in does not know the selector ${sel}`);
                return (!m[1] || m[1].toUpperCase() === this.tagName) && (m[2].match(/[#.][\w-]+|\[[^\]]+\]/g) || []).every((p) => {
                    if (p[0] === '#') return this.id === p.slice(1);
                    if (p[0] === '.') return this.classList.contains(p.slice(1));
                    const [, k, v] = p.match(/^\[([\w-]+)(?:="([^"]*)")?\]$/), d = k.startsWith('data-') && camel(k.slice(5));
                    const has = d ? d in this.dataset : k in this.attrs;
                    return has && (v === undefined || (d ? this.dataset[d] : this.attrs[k]) === v);
                });
            }
            matches(sel) {
                return sel.split(',').some((one) => {
                    const p = one.trim().split(/\s+/);
                    if (!this.is(p.pop())) return false;
                    let a = this.parentElement;
                    for (; p.length; a = a.parentElement) { while (a && !a.is(p[p.length - 1])) a = a.parentElement; if (!a) return false; p.pop(); }
                    return true;
                });
            }
            closest(sel) { for (let n = this; n && n.tagName !== '#DOCUMENT'; n = n.parentElement) if (n.matches(sel)) return n; return null; }
            all() { return this.children.flatMap((c) => [c, ...c.all()]); }
            querySelectorAll(sel) { return this.all().filter((n) => n.matches(sel)); }
            querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
            addEventListener(t, f) { (this.listeners[t] ||= []).push(f); }
            removeEventListener(t, f) { this.listeners[t] = (this.listeners[t] || []).filter((x) => x !== f); }
            fire(type, more) {
                const e = { type, target: this, cancelable: true, preventDefault() {}, stopPropagation() { e.stop = true; }, ...more };
                for (let n = this; n && !e.stop; n = n.parentElement) {
                    e.currentTarget = n;
                    if (n['on' + type]) n['on' + type](e);
                    for (const f of n.listeners[type] || []) f(e);
                }
            }
            focus() {} blur() {} setPointerCapture() {}
        }
        function parse(html) {
            const root = new Node('html');
            let cur = root;
            for (const m of html.replace(/<!--[\s\S]*?-->|<!DOCTYPE[^>]*>/gi, '').matchAll(/<(\/?)([\w-]+)([^>]*?)(\/?)>|([^<]+)/g)) {
                if (m[5]) { if (m[5].trim() && !cur.children.length) cur.text = m[5].trim(); continue; }
                if (m[2] === 'html') continue;
                if (m[1]) { const n = cur.closest(m[2]); if (n && n.parentElement) cur = n.parentElement; continue; }
                const n = new Node(m[2]);
                for (const a of m[3].matchAll(/([\w-]+)(?:="([^"]*)")?/g)) n.setAttribute(a[1], a[2] ?? '');
                cur.appendChild(n);
                if (!m[4] && !/^(meta|link|input|img|br)$/.test(m[2])) cur = n;
            }
            return root;
        }
        const html = fs.readFileSync(path.join(webroot, 'index.html'), 'utf8');
        const script = new vm.Script(src, { filename: 'index.js' });
        // every promise that can go on has gone on
        const settled = () => new Promise((r) => setImmediate(r));

        // the phone: packages are lines [user, package, uid] as pm knows them now, saved is the exclusion file (a string is
        // written as it is), driver the uids excluded now
        const readLines = (f) => (fs.existsSync(at(f)) ? fs.readFileSync(at(f), 'utf8').split('\n').filter(Boolean) : []);
        const phone = {
            install: (packages) => fs.writeFileSync(at('packages'), packages.map((p) => `${p.join(' ')}\n`).join('')),
            pm: (mode) => fs.writeFileSync(at('pm.mode'), `${mode}\n`),
            refuse: (...uids) => fs.writeFileSync(at('nm.refuse'), uids.map((u) => `${u}\n`).join('')),
            dead: () => fs.writeFileSync(at('nm.dead'), ''),
            full: () => fs.writeFileSync(at('bin/base64'), '#!/bin/sh\nprintf half\nexit 1\n', { mode: 0o755 }),
            tool: (name, text) => fs.writeFileSync(at('bin', name), text, { mode: 0o755 }),
            isolated: (state) => fs.writeFileSync(at('isolated'), `${state}\n`),
            // the switch in the driver, and whether the next boot turns it on
            blocking: () => [readLines('isolated')[0], fs.existsSync(at('adb/nomount/.block_isolated_uids'))],
            driver: () => readLines('driver').sort(),
            text: () => (fs.existsSync(FILE) ? fs.readFileSync(FILE, 'utf8') : null),
            saved: () => JSON.parse(phone.text() ?? '[]'),
            reset({ packages = [], users = [[0, 'Owner'], [10, 'Work']], saved = null, driver = [] } = {}) {
                for (const f of ['nm.log', 'pm.log', 'nm.dead', 'bin/base64', 'bin/mv', 'disk', 'cuts', 'pwned', 'adb/nomount']) fs.rmSync(at(f), { recursive: true, force: true });
                fs.mkdirSync(at('adb/nomount'));
                fs.writeFileSync(at('users'), users.map((u) => `${u.join(' ')}\n`).join(''));
                fs.writeFileSync(at('driver'), driver.map((u) => `${u}\n`).join(''));
                phone.install(packages); phone.pm('ok'); phone.refuse(); phone.isolated(0); phone.tool('sync', SYNC);
                if (saved !== null) fs.writeFileSync(FILE, typeof saved === 'string' ? saved : JSON.stringify(saved));
            },
        };

        // the answers to commands that are not about apps and exclusions (home page, modules, theme): each runs once
        const others = new Map();

        // list: what the manager tells the page, [user, package, uid, label, system]; it may be older than what pm says.
        // legacy: a manager without ksu.pm(), which names an app once for each user that has it, but knows only the uid of the
        // last of them; late: whose list is empty until lateFor(ms) have passed.
        // look: a row about colours, theme and texts; its commands about them run each time, those about apps and exclusions
        // only with apps. colors: what the manager's colors.css sets; night: the system is dark; files(url): how a file of the
        // page fails ('missing', 'error', 'cut') or how many ms it takes; lost, slow: a command whose answer never comes or
        // takes three seconds; during(page): what the user does one second after the page was opened
        function openPage({ list = [], store = {}, legacy = false, late = false, look = null }) {
            const root = parse(html), document = new Node('#document'), timers = [], stack = [{ s: null }], onWindow = {};
            let now = 1.7e12, seq = 0;
            const born = now;
            let ready = late ? Infinity : 0; // an older manager answers with an empty list until it has read the apps
            const page = { list, store, toasts: [], left: Infinity, painted: [], cmds: [], night: !!look?.night }, nights = [];
            const later = (fn, ms = 0, ...a) => { timers.push({ at: now + Math.max(0, Number(ms) || 0), id: ++seq, fn: () => fn(...a) }); return seq; };
            const cancel = (id) => { const i = timers.findIndex((t) => t.id === id); if (i >= 0) timers.splice(i, 1); };
            document.appendChild(root); root.clientHeight = 800;
            Object.assign(document, { documentElement: root, body: root.querySelector('body'), createElement: (t) => new Node(t), createDocumentFragment: () => new Node('#frag'),
                createTextNode: (t) => { const n = new Node('#text'); n.text = String(t); return n; }, getElementById: (id) => document.all().find((n) => n.id === id) || null });
            // the manager runs a command while the page stands still and hands the result over later, in the order of the
            // commands; after `left` of them the page is closed: nothing runs and nothing answers any more
            const exec = (cmd, _options, key) => {
                if (page.left-- <= 0) return;
                const own = look && !look.apps ? /theme|^getprop|overlay/.test(cmd) : /uid|exclusion|clear all|\bpm\b|package/.test(cmd) || (look && /theme/.test(cmd));
                let r = own ? null : others.get(cmd);
                if (!r) r = spawnSync('sh', ['-c', cmd.split('/data/adb').join(at('adb'))], { encoding: 'utf8', cwd: T, env: { ...process.env, T, PATH: `${at('bin')}:${process.env.PATH}` } });
                if (!own) others.set(cmd, r);
                page.cmds.push(cmd);
                now += 5;
                if (look?.lost?.test(cmd)) return;
                later(() => ctx[key]?.(r.status, r.stdout.replace(/\n$/, ''), r.stderr.replace(/\n$/, '')), look?.slow?.test(cmd) ? 3000 : 1);
            };
            const entries = (n) => page.list.filter((a) => a[1] === n).map(([userId, packageName, uid, appLabel, isSystem]) => ({ packageName, appLabel, uid, userId, isSystem: !!isSystem }));
            const info = (json, one) => JSON.stringify(JSON.parse(json).flatMap((n) => {
                const e = entries(n);
                if (!e.length) return [{ packageName: n, error: 'Package not found or inaccessible' }];
                return one ? [{ ...e[e.length - 1], userId: undefined }] : e.sort((a, b) => a.uid - b.uid);
            }));
            const eachUser = () => page.list.map((a) => a[1]).sort(), names = () => JSON.stringify([...new Set(eachUser())]);
            const history = { replaceState: (s) => { stack[stack.length - 1] = { s }; }, pushState: (s) => stack.push({ s }), back: () => history.go(-1),
                go: (n) => later(() => { while (n++ < 0 && stack.length > 1) stack.pop(); for (const f of onWindow.popstate || []) f({ state: stack[stack.length - 1].s }); }, 1) };
            // a colour as the page sees it: what it set itself, else styles.css, else colors.css, which styles.css imports
            const colour = (n) => (look ? root.style[n] ?? { '--md-sys-color-primary': '#6750a4' }[n] ?? look.colors?.[n] ?? '' : '');
            const paint = () => { const c = root.style['--md-sys-color-primary']; if (c !== page.painted[page.painted.length - 1]) page.painted.push(c); };
            const file = async (u) => {
                const how = look?.files?.(u), f = path.join(webroot, u);
                if (how === 'error') throw new TypeError('Failed to fetch');
                if (how > 0) await new Promise((r) => later(r, how));
                return { ok: how !== 'missing' && fs.existsSync(f), json: async () => JSON.parse(fs.readFileSync(f, 'utf8').slice(0, how === 'cut' ? 200 : undefined)) };
            };
            class PageDate extends Date { constructor(...a) { if (a.length) super(...a); else super(now); } static now() { return now; } }
            const ctx = vm.createContext({
                document, history, console: { log() {}, warn() {}, error() {} }, setTimeout: later, clearTimeout: cancel, btoa, atob, Intl, Date: PageDate,
                performance: { now: () => now - born }, navigator: { language: 'en-US' }, Node, HTMLElement: Node, HTMLImageElement: Node, customElements: { define() {} },
                innerHeight: 800, IntersectionObserver: class { observe() {} disconnect() {} }, requestAnimationFrame: (f) => later(() => f(now - born), 16), cancelAnimationFrame: cancel,
                matchMedia: () => ({ get matches() { return page.night; }, addEventListener: (t, f) => nights.push(f) }), getComputedStyle: () => ({ getPropertyValue: colour }),
                localStorage: { getItem: (k) => (k in store ? store[k] : null), setItem: (k, v) => { store[k] = String(v); }, removeItem: (k) => { delete store[k]; } },
                fetch: file,
                addEventListener: (t, f) => (onWindow[t] ||= []).push(f),
                ksu: { exec, toast: (t) => page.toasts.push(String(t)),
                    listPackages: () => (now < ready ? '[]' : js(eachUser())), getPackagesInfo: (j) => info(j, true),
                    ...(legacy ? {} : { pm: () => ({ listPackages: names, getPackagesInfo: (j) => info(j, false) }) }) },
            });
            ctx.window = ctx.globalThis = ctx;
            // the next timer that is due before `end`; false when there is none
            page.step = async (end = Infinity) => {
                await settled();
                timers.sort((a, b) => a.at - b.at || a.id - b.id);
                if (!timers.length || timers[0].at > end) return false;
                const t = timers.shift();
                now = Math.max(now, t.at);
                t.fn();
                await settled();
                paint();
                return true;
            };
            page.wait = async (ms) => { const end = now + ms; while (await page.step(end)); now = Math.max(now, end); };
            page.idle = async () => { const end = now + 60000; while (await page.step()) if (now > end) throw new Error('the page never comes to rest'); };
            page.until = async (done, what) => { while (!done()) if (!await page.step()) throw new Error(`${what} never happened`); };
            page.$ = (s) => document.querySelector(s);
            page.$$ = (s) => document.querySelectorAll(s);
            page.start = async () => {
                script.runInContext(ctx);
                paint();
                if (look?.during) later(() => look.during(page), 1000);
                for (const f of document.listeners.DOMContentLoaded || []) f();
                await page.idle();
                page.$$('.nav-item').find((n) => n.dataset.target === 'view-exclusions').fire('click');
                await page.idle();
                return page;
            };
            // what the user does
            page.lateFor = (ms) => { ready = now + ms; };
            page.back = () => history.back();
            page.press = (sel) => page.$(sel).fire('click');
            page.picker = async () => { page.press('#fab-add-exclusion'); await page.idle(); };
            page.type = (text) => { const i = page.$('#app-search-input'); i.value = text; i.fire('input'); };
            page.rows = () => page.$$('#app-list-container .app-item');
            page.names = () => page.rows().map((n) => n.dataset.pkg);
            page.row = (pkg, user = 0) => {
                const n = page.rows().find((r) => r.dataset.pkg === pkg && Math.floor(Number(r.dataset.uid) / 100000) === user);
                if (!n) throw new Error(`${pkg} of user ${user} is not in the picker: ${page.names()}`);
                return n;
            };
            page.tap = (...a) => { const n = page.row(...a); n.fire('touchstart', { touches: [{ pageY: 0 }] }); n.fire('touchend'); n.fire('click'); };
            page.hold = async (...a) => { const n = page.row(...a); n.fire('touchstart', { touches: [{ pageY: 0 }] }); await page.wait(520); n.fire('touchend'); };
            page.pull = async (list = '#app-list-container') => {
                const c = page.$(list);
                c.fire('touchstart', { touches: [{ pageY: 10 }] }); c.fire('touchmove', { touches: [{ pageY: 400 }] }); c.fire('touchend');
                await page.idle();
            };
            page.marked = () => page.$$('#app-list-container .app-item.selected').map((n) => `${n.dataset.pkg}@${Math.floor(Number(n.dataset.uid) / 100000)}`).sort();
            page.marking = () => page.$('#modal-fab-action').classList.contains('mode-check');
            page.cards = () => page.$$('#exclusions-list .setting-item').map((n) => n.dataset.uid).sort();
            page.card = (uid) => page.$$('#exclusions-list .setting-item').find((n) => n.dataset.uid === uid);
            page.del = (uid) => page.card(uid).querySelector('.btn-delete').fire('click');
            // the settings: a choice in a menu, a switch, a code typed into the colour dialog, light or dark of the system
            page.tab = async (view) => { page.$$('.nav-item').find((n) => n.dataset.target === view).fire('click'); await page.idle(); };
            page.choose = (menu, text) => page.$$(`${menu} .custom-select-option`).find((n) => n.textContent === text).fire('click');
            page.flip = (id, on) => { const sw = page.$(`${id} input`); sw.checked = on; sw.fire('change'); };
            page.hex = (text) => { const i = page.$('#adv-hex-input'); i.value = text; i.fire('input'); i.fire('blur'); };
            page.setNight = (on) => { page.night = on; for (const f of nights) f({ matches: on }); };
            // one app, and several by a long press on the first
            page.add = async (...a) => { await page.picker(); page.toasts.length = 0; page.tap(...a); await page.idle(); };
            page.mark = async (first, ...more) => { await page.picker(); page.toasts.length = 0; await page.hold(...first); for (const a of more) page.tap(...a); };
            page.addAll = async (...apps) => { await page.mark(...apps); page.press('#modal-fab-action'); await page.idle(); };
            page.manual = async (text) => {
                await page.picker(); page.toasts.length = 0;
                page.press('#modal-fab-action'); await page.idle();
                page.$('#manual-uid-input').value = text; page.press('#btn-confirm-uid'); await page.idle();
            };
            return page.start();
        }

        const js = JSON.stringify;
        const row = async (name, body) => { try { await body((got, want, what) => { if (js(got) !== js(want)) throw new Error(`${what}: ${js(got)}, want ${js(want)}`); }); } catch (e) { fail(`${name}: ${e.message}`); } };
        const need = (ok, what) => { if (!ok) throw new Error(what); };
        const uidOf = (pkg) => phone.saved().filter((a) => a.pkg === pkg).map((a) => String(a.uid)).sort();
        const says = (page, key) => page.toasts.some((t) => t.includes(en[key]));
        // the app is excluded and the page says so: neither "failed" nor "error", but something
        const saysDone = (page) => need(page.toasts.length && !says(page, 'blocked_saved') && !page.toasts.some((t) => /fail|error/i.test(t)), `the page says ${js(page.toasts)}`);
        const count = (log, uid) => readLines(log).filter((l) => l.startsWith('uid add ')).join(' ').split(' ').filter((w) => w === uid).length;

        // names that a search for p.bank finds as well stand before and after it
        const LIST = [[0, 'a.p.bank', 10231, 'Abank'], [0, 'pxbank', 10232, 'Xbank'], [0, 'p.bank', 10234, 'Bank'], [0, 'p.bank.beta', 10235, 'Beta'], [0, 'p.two', 10222, 'Two'], [0, 'p.three', 10333, 'Three'],
            [10, 'p.bank', 1010234, 'Bank'], [10, 'p.bank.beta', 1010235, 'Beta'], [10, 'p.two', 1010222, 'Two']];
        const now = (list) => list.map(([user, pkg, uid]) => [user, pkg, uid]);
        // Bank was removed and installed again in both users, the uids it had belong to an app that is new
        const LATER = now(LIST).map(([u, p, id]) => [u, p, p === 'p.bank' ? id + 67 : id]).concat([[0, 'p.new', 10234], [10, 'p.new', 1010234]]);
        const OLD = [{ uid: '010100', label: 'Older', pkg: 'p.older', note: 'x' }, { uid: '10101', label: 'Größer "1"', pkg: 'p.old' }];

        try {
            // --- an app that was installed again has another uid than the list of the page and that of the manager say
            const stale = {
                'page still open': async () => { const p = await openPage({ list: LIST }); await p.picker(); p.press('#btn-close-modal'); await p.idle(); phone.install(LATER); return p; },
                'app list stored by an earlier visit': async () => { const q = await openPage({ list: LIST }); await q.picker(); phone.install(LATER); return openPage({ list: LIST, store: q.store }); },
                'app list pulled to refresh': async () => { const p = await openPage({ list: LIST }); await p.picker(); phone.install(LATER); await p.pull(); p.press('#btn-close-modal'); await p.idle(); return p; },
                'manager without ksu.pm': async () => { const p = await openPage({ list: LIST, legacy: true }); await p.picker(); p.press('#btn-close-modal'); await p.idle(); phone.install(LATER); return p; },
            };
            for (const [name, open] of Object.entries(stale)) await row(`app installed again, ${name}: the uid it has now is excluded, saved and shown`, async (want) => {
                phone.reset({ packages: now(LIST) });
                const p = await open();
                await p.add('p.bank');
                want(phone.driver(), ['10301'], 'excluded in the driver');
                want(uidOf('p.bank'), ['10301'], 'saved for the app');
                want(p.cards(), ['10301'], 'cards');
                saysDone(p);
            });
            await row('app installed again: the message names the uid it has now', async () => {
                phone.reset({ packages: now(LIST) });
                const p = await stale['page still open']();
                await p.add('p.bank');
                need(p.toasts.some((t) => t.includes('10301')) && !p.toasts.some((t) => t.includes('10234')), `the page says ${js(p.toasts)}`);
            });
            await row('app installed again, several marked: each is excluded by the uid it has now', async (want) => {
                phone.reset({ packages: now(LIST) });
                const p = await stale['page still open']();
                await p.addAll(['p.two'], ['p.bank'], ['p.three']);
                want(phone.driver(), ['10222', '10301', '10333'], 'excluded in the driver');
                want(phone.saved().map((a) => [a.pkg, String(a.uid)]).sort(), [['p.bank', '10301'], ['p.three', '10333'], ['p.two', '10222']], 'saved');
                want(p.cards(), ['10222', '10301', '10333'], 'cards');
                saysDone(p);
            });
            await row('app installed again in a work profile: the uid of that user is excluded', async (want) => {
                phone.reset({ packages: now(LIST) });
                const p = await stale['page still open']();
                await p.add('p.bank', 10);
                want(phone.driver(), ['1010301'], 'excluded in the driver');
                want(uidOf('p.bank'), ['1010301'], 'saved for the app');
            });
            await row('app installed again, marked for both users: each user gets its own uid', async (want) => {
                phone.reset({ packages: now(LIST) });
                const p = await stale['page still open']();
                await p.addAll(['p.bank', 0], ['p.bank', 10]);
                want(phone.driver(), ['10301', '1010301'].sort(), 'excluded in the driver');
                want(uidOf('p.bank'), ['10301', '1010301'].sort(), 'saved for the app');
            });
            for (const several of [false, true]) await row(`app installed again that is saved with its old uid, ${several ? 'several marked' : 'one tapped'}: the new uid is added, the old entry stays as it is`, async (want) => {
                const old = { uid: '10234', label: 'Bank', pkg: 'p.bank' };
                phone.reset({ packages: now(LIST), saved: [old], driver: ['10234'] });
                const p = await stale['page still open']();
                await (several ? p.addAll(['p.bank'], ['p.two']) : p.add('p.bank'));
                need(phone.driver().includes('10301'), `excluded in the driver: ${phone.driver()}`);
                want(phone.saved()[0], old, 'entry that was there');
                want(uidOf('p.bank'), ['10234', '10301'], 'saved for the app');
            });

            // --- no answer about the uid: the one of the list, as it always was
            const lost = { gone: 'no pm', stopped: 'package service not running', silent: 'empty answer', old: 'pm without -U', nouid: 'answer without a uid', cut: 'answer cut off before the uid' };
            for (const [mode, name] of Object.entries(lost)) await row(`uid not told (${name}): the uid of the list is excluded`, async (want) => {
                phone.reset({ packages: now(LIST) });
                const p = await openPage({ list: LIST });
                phone.pm(mode);
                await p.add('p.bank');
                saysDone(p);
                await p.addAll(['p.two'], ['p.bank', 10]);
                saysDone(p);
                want(phone.driver(), ['10222', '10234', '1010234'].sort(), 'excluded in the driver');
                want(p.cards(), phone.driver(), 'cards');
                want(phone.saved().map((a) => String(a.uid)).sort(), phone.driver(), 'saved');
            });
            await row('app that is gone for this user: the uid of the list is excluded, not that of a longer name or another user', async (want) => {
                phone.reset({ packages: now(LIST).filter(([u, p]) => !(u === 0 && p === 'p.bank')) });
                const p = await openPage({ list: LIST });
                await p.add('p.bank');
                await p.addAll(['p.three'], ['p.two']);
                want(phone.driver(), ['10222', '10234', '10333'], 'excluded in the driver');
            });
            await row('package name with shell characters: nothing of it is run', async (want) => {
                const evil = "p.x';touch pwned;'$(touch pwned)`touch pwned`";
                phone.reset({ packages: now(LIST) });
                const p = await openPage({ list: LIST.concat([[0, evil, 10666, 'Evil'], [0, '--user', 10667, 'Option']]) });
                await p.add(evil);
                await p.addAll([evil], ['--user']);
                want(fs.existsSync(at('pwned')), false, 'command in the name was run');
                want(phone.driver(), ['10666', '10667'], 'excluded in the driver');
            });
            await row('thirty marked apps of two users: all excluded with their own uid, without a pm call for each', async (want) => {
                const many = [0, 10].flatMap((u) => Array.from({ length: 300 }, (_, i) => [u, `m.app${String(i).padStart(3, '0')}`, u * 100000 + 11000 + i, `App ${String(i).padStart(3, '0')} ${u}`]));
                phone.reset({ packages: now(many) });
                const p = await openPage({ list: many });
                await p.picker();
                want(p.rows().length, 25, 'rows drawn at first out of 600');
                const marked = many.filter(([, n]) => /^m\.app0(0\d|1[0-4])$/.test(n));
                p.type('app 00'); await p.idle();
                await p.hold(marked[0][1], marked[0][0]);
                for (const [u, n] of marked.slice(1).filter(([, n]) => n < 'm.app010')) p.tap(n, u);
                p.type('app 01'); await p.idle();
                for (const [u, n] of marked.filter(([, n]) => n >= 'm.app010')) p.tap(n, u);
                const before = readLines('pm.log').length;
                p.press('#modal-fab-action'); await p.idle();
                want(phone.driver(), marked.map((a) => String(a[2])).sort(), 'excluded in the driver');
                need(readLines('pm.log').length - before < 15, `${readLines('pm.log').length - before} calls of pm for 30 apps`);
                need(p.toasts.some((t) => /\b30\b/.test(t)), `the page says ${js(p.toasts)}`);
            });

            // --- a uid typed by hand has no package
            for (const [typed, uid] of [['10999', '10999'], ['010234', '10234'], ['1010999', '1010999'], ['4294967294', '4294967294'], ['4294967295', '4294967295'], ['4294967296', null], ['10999; touch pwned', null], ['', null]])
                await row(`uid typed by hand (${typed || 'nothing'}): ${uid ? `${uid} is excluded and saved` : 'refused, nothing is excluded or saved'}`, async (want) => {
                    phone.reset({ packages: LATER });
                    const p = await openPage({ list: LIST });
                    await p.manual(typed);
                    want(phone.driver(), uid ? [uid] : [], 'excluded in the driver');
                    want(phone.saved().map((a) => [a.uid, a.pkg]), uid ? [[uid, 'System/Manual']] : [], 'saved');
                    want(fs.existsSync(at('pwned')), false, 'command in the uid was run');
                    if (uid) saysDone(p); else want(says(p, 'invalid_uid'), typed !== '', 'message about the uid');
                });

            // --- marks: two apps with the same uid are two apps
            const SHARED = LIST.concat([[0, 'p.share.one', 10500, 'Share One'], [0, 'p.share.two', 10500, 'Share Two']]);
            const shared = async () => { phone.reset({ packages: now(SHARED) }); return openPage({ list: SHARED }); };
            await row('two apps with the same uid: both stay marked', async (want) => {
                const p = await shared();
                await p.mark(['p.share.one'], ['p.share.two']);
                want(p.marked(), ['p.share.one@0', 'p.share.two@0'], 'marked');
                want(p.marking(), true, 'multi-select mode');
            });
            await row('two apps with the same uid: taking one mark away leaves the other', async (want) => {
                const p = await shared();
                await p.mark(['p.share.one'], ['p.share.two']);
                p.tap('p.share.one');
                want(p.marked(), ['p.share.two@0'], 'marked');
                want(p.marking(), true, 'multi-select mode');
                p.tap('p.share.two');
                want([p.marked(), p.marking()], [[], false], 'marks and mode after the last mark went');
            });
            await row('two apps with the same uid: the list drawn again shows only the mark that was set', async (want) => {
                const p = await shared();
                await p.mark(['p.share.one']);
                p.type('share'); await p.idle();
                want(p.names(), ['p.share.one', 'p.share.two'], 'found');
                want(p.marked(), ['p.share.one@0'], 'marked');
            });
            const twice = async (want, p, uids, n) => {
                p.press('#modal-fab-action'); await p.idle();
                want(phone.driver(), uids, 'excluded in the driver');
                want(p.cards(), uids, 'cards');
                want([...new Set(phone.saved().map((a) => String(a.uid)))].sort(), uids, 'uids saved');
                want(count('nm.log', '10500'), 1, 'times the uid was sent to the driver');
                saysDone(p);
                need(p.toasts.some((t) => new RegExp(`\\b${n}\\b`).test(t)), `${n} apps added, the page says ${js(p.toasts)}`);
            };
            await row('two apps with the same uid, both added: the uid is sent once, two apps are reported', async (want) => {
                const p = await shared();
                await p.mark(['p.share.one'], ['p.share.two']);
                await twice(want, p, ['10500'], 2);
                p.del('10500'); await p.idle();
                want([phone.driver(), phone.saved(), p.cards()], [[], [], []], 'driver, file and cards after its card was deleted');
            });
            await row('two apps with the same uid and a third one, all added: both uids are excluded, three apps are reported', async (want) => {
                const p = await shared();
                await p.mark(['p.two'], ['p.share.one'], ['p.share.two']);
                await twice(want, p, ['10222', '10500'], 3);
            });
            await row('two marked apps that had the same uid until they were installed again: each is excluded by its own', async (want) => {
                phone.reset({ packages: now(SHARED).map(([u, p, id]) => [u, p, p === 'p.share.two' ? 10501 : id]) });
                const p = await openPage({ list: SHARED });
                await p.addAll(['p.share.one'], ['p.share.two']);
                want(phone.driver(), ['10500', '10501'], 'excluded in the driver');
                want([uidOf('p.share.one'), uidOf('p.share.two')], [['10500'], ['10501']], 'saved for the apps');
                saysDone(p);
            });
            await row('two marked apps that have the same uid only since they were installed again: the uid is sent once', async (want) => {
                phone.reset({ packages: now(SHARED) });
                const p = await openPage({ list: SHARED.map((a) => (a[1] === 'p.share.two' ? [0, a[1], 10501, a[3]] : a)) });
                await p.mark(['p.share.one'], ['p.share.two']);
                await twice(want, p, ['10500'], 2);
            });
            await row('the same app of two users: marked, unmarked and excluded on their own', async (want) => {
                phone.reset({ packages: now(LIST) });
                const p = await openPage({ list: LIST });
                await p.mark(['p.bank', 0], ['p.bank', 10], ['p.two', 10]);
                want(p.marked(), ['p.bank@0', 'p.bank@10', 'p.two@10'], 'marked');
                p.tap('p.bank', 0);
                want(p.marked(), ['p.bank@10', 'p.two@10'], 'marked after one mark went');
                p.press('#modal-fab-action'); await p.idle();
                want(phone.driver(), ['1010222', '1010234'], 'excluded in the driver');
            });
            await row('marks: a search keeps them, also those it hides, and all are added', async (want) => {
                phone.reset({ packages: now(LIST) });
                const p = await openPage({ list: LIST });
                await p.mark(['p.three'], ['p.two']);
                p.type('two'); await p.idle();
                want(p.marked(), ['p.two@0'], 'marked in the search');
                p.type(''); await p.idle();
                want(p.marked(), ['p.three@0', 'p.two@0'], 'marked after the search');
                p.type('beta'); await p.idle();
                p.press('#modal-fab-action'); await p.idle();
                want(phone.driver(), ['10222', '10333'], 'excluded in the driver');
                need(p.toasts.some((t) => /\b2\b/.test(t)), `the page says ${js(p.toasts)}`);
            });
            await row('marks: the last one that goes, the close button, a tap beside the list and the back key end the mode', async (want) => {
                phone.reset({ packages: now(LIST) });
                const p = await openPage({ list: LIST });
                for (const end of [async () => p.tap('p.two'), async () => p.press('#btn-close-modal'), async () => p.press('#app-selector-modal'), async () => p.back()]) {
                    await p.mark(['p.two']);
                    want([p.marked(), p.marking()], [['p.two@0'], true], 'marks and mode');
                    await end(); await p.idle();
                    want([p.marked(), p.marking()], [[], false], 'marks and mode afterwards');
                    if (p.$('#app-selector-modal').classList.contains('active')) { p.press('#btn-close-modal'); await p.idle(); }
                }
                await p.add('p.bank');
                want(phone.driver(), ['10234'], 'excluded by the next single tap');
            });

            // --- an app the driver has already
            await row('several marked, one of them excluded already: nothing failed', async (want) => {
                phone.reset({ packages: now(LIST), saved: [{ uid: '10234', label: 'Bank', pkg: 'p.bank' }], driver: ['10234'] });
                const p = await openPage({ list: LIST });
                await p.addAll(['p.bank'], ['p.two']);
                want(phone.driver(), ['10222', '10234'], 'excluded in the driver');
                want(phone.saved().map((a) => a.uid), ['10234', '10222'], 'saved');
                saysDone(p);
            });
            await row('several marked, all of them excluded already: nothing failed', async (want) => {
                phone.reset({ packages: now(LIST), saved: [{ uid: '10234', label: 'Bank', pkg: 'p.bank' }, { uid: '10222', label: 'Two', pkg: 'p.two' }], driver: ['10222', '10234'] });
                const p = await openPage({ list: LIST });
                await p.addAll(['p.bank'], ['p.two']);
                want([phone.driver(), p.cards()], [['10222', '10234'], ['10222', '10234']], 'driver and cards');
                saysDone(p);
            });
            await row('one app that is excluded in the driver but not saved: nothing failed, it is saved', async (want) => {
                phone.reset({ packages: now(LIST), driver: ['10234'] });
                const p = await openPage({ list: LIST });
                await p.add('p.bank');
                want([phone.driver(), uidOf('p.bank')], [['10234'], ['10234']], 'driver and file');
                saysDone(p);
            });
            await row('apps that are saved but not in the driver are sent to it again', async (want) => {
                phone.reset({ packages: now(LIST), saved: [{ uid: '10234', label: 'Bank', pkg: 'p.bank' }, { uid: '10222', label: 'Two', pkg: 'p.two' }] });
                const p = await openPage({ list: LIST });
                await p.add('p.bank');
                want(phone.driver(), ['10234'], 'excluded after a single tap');
                saysDone(p);
                await p.addAll(['p.two'], ['p.three']);
                want(phone.driver(), ['10222', '10234', '10333'], 'excluded after several marks');
                want(phone.saved().map((a) => a.uid), ['10234', '10222', '10333'], 'saved');
                saysDone(p);
            });
            // the uids next to it that hold the same digits are there: only the uid itself counts
            for (const several of [false, true]) await row(`uid the driver refuses, ${several ? 'several marked and another one there already' : 'one tapped'}: saved, and said to be not active`, async (want) => {
                phone.reset({ packages: now(LIST), driver: ['1010222', '102220', '10234'] });
                phone.refuse('10222');
                const p = await openPage({ list: LIST });
                await (several ? p.addAll(['p.bank'], ['p.two'], ['p.three']) : p.add('p.two'));
                need(!phone.driver().includes('10222'), 'the driver took it');
                want(uidOf('p.two'), ['10222'], 'saved for the app');
                want(says(p, 'blocked_saved'), true, `"saved, not active" among ${js(p.toasts)}`);
                if (several) need(phone.driver().includes('10333'), 'the uid after the refused one is not excluded');
            });
            await row('uid the driver refuses, several marked and all of them saved before: said to be not active', async (want) => {
                const had = [{ uid: '10234', label: 'Bank', pkg: 'p.bank' }, { uid: '10222', label: 'Two', pkg: 'p.two' }];
                phone.reset({ packages: now(LIST), saved: had, driver: ['10234'] });
                phone.refuse('10222');
                const p = await openPage({ list: LIST });
                await p.addAll(['p.bank'], ['p.two']);
                want([phone.driver(), phone.saved()], [['10234'], had], 'driver and file');
                want(says(p, 'blocked_saved'), true, `"saved, not active" among ${js(p.toasts)}`);
            });
            for (const several of [false, true]) await row(`driver gone while the page is open, ${several ? 'several marked' : 'one tapped'}: saved, and said to be not active`, async (want) => {
                phone.reset({ packages: now(LIST), saved: OLD });
                const p = await openPage({ list: LIST });
                phone.dead();
                await (several ? p.addAll(['p.bank'], ['p.two']) : p.add('p.bank'));
                want(phone.saved().map((a) => a.pkg), ['p.older', 'p.old', 'p.bank'].concat(several ? ['p.two'] : []), 'saved');
                want(says(p, 'blocked_saved'), true, `"saved, not active" among ${js(p.toasts)}`);
            });

            // --- the file
            await row('exclusion file: old entries stay as they are, a new one has uid, label and pkg, and service.sh finds every uid', async (want) => {
                phone.reset({ packages: now(LIST), saved: OLD });
                const p = await openPage({ list: LIST });
                await p.add('p.bank');
                await p.addAll(['p.two'], ['p.two', 10]);
                want(phone.saved().slice(0, 2), OLD, 'old entries');
                want(phone.saved().slice(2).map(({ uid, label, pkg }) => ({ uid, label, pkg })), [{ uid: '10234', label: 'Bank', pkg: 'p.bank' }, { uid: '10222', label: 'Two', pkg: 'p.two' }, { uid: '1010222', label: 'Two', pkg: 'p.two' }], 'new entries');
                want(phone.text().match(/"uid":"[0-9]*"/g), ['010100', '10101', '10234', '10222', '1010222'].map((u) => `"uid":"${u}"`), 'uids as service.sh reads them');
            });
            for (const several of [false, true]) await row(`exclusion saved with leading zeros, its app added again ${several ? 'with another one' : 'alone'}: no second entry for the uid`, async (want) => {
                const old = { uid: '010234', label: 'Bank', pkg: 'p.bank' };
                phone.reset({ packages: now(LIST), saved: [old] });
                const p = await openPage({ list: LIST });
                await (several ? p.addAll(['p.bank'], ['p.two']) : p.add('p.bank'));
                want(phone.driver(), several ? ['10222', '10234'] : ['10234'], 'excluded in the driver');
                want(phone.saved().filter((a) => Number(a.uid) === 10234), [old], 'entries for the uid');
            });
            for (const [name, text] of [['cut off', '[{"uid":"10101","label":"Old"'], ['empty', ''], ['no list', '{"uid":"10101"}']]) await row(`exclusion file that cannot be read (${name}): adding is an error, the file stays as it is`, async (want) => {
                phone.reset({ packages: now(LIST), saved: text });
                const p = await openPage({ list: LIST });
                await p.add('p.bank');
                want([says(p, 'error_blocking'), phone.text()], [true, text], 'error for a single tap, file');
                await p.addAll(['p.two'], ['p.three']);
                want([says(p, 'error_blocking'), phone.text()], [true, text], 'error for several marks, file');
            });
            await row('exclusion file that cannot be written: adding is an error, the file stays as it is', async (want) => {
                phone.reset({ packages: now(LIST), saved: OLD });
                const p = await openPage({ list: LIST });
                phone.full();
                await p.add('p.bank');
                want([says(p, 'error_blocking'), phone.saved()], [true, OLD], 'error for a single tap, file');
                await p.addAll(['p.two'], ['p.three']);
                want([says(p, 'error_blocking'), phone.saved()], [true, OLD], 'error for several marks, file');
            });
            for (const several of [false, true]) await row(`page closed in the middle of adding ${several ? 'several apps' : 'an app'}: no entry is lost, the next page shows the driver and adds it again`, async (want) => {
                for (let left = 0; left < 12; left++) {
                    phone.reset({ packages: now(LIST), saved: OLD, driver: ['10100', '10101'] });
                    const p = await openPage({ list: LIST });
                    await p.picker();
                    if (several) { await p.hold('p.bank'); p.tap('p.two'); }
                    p.left = left;
                    if (several) p.press('#modal-fab-action'); else p.tap('p.bank');
                    await p.idle();
                    want(phone.saved().slice(0, 2), OLD, `old entries, closed after ${left} commands`);
                    const q = await openPage({ list: LIST });
                    want(q.cards(), phone.driver(), `cards of the next page, closed after ${left} commands`);
                    await (several ? q.addAll(['p.bank'], ['p.two']) : q.add('p.bank'));
                    want(phone.driver(), ['10100', '10101'].concat(several ? ['10222', '10234'] : ['10234']), 'excluded after adding again');
                    want(phone.saved().map((a) => a.pkg), ['p.older', 'p.old', 'p.bank'].concat(several ? ['p.two'] : []), 'saved after adding again');
                    if (p.left > 0) return;
                }
            });

            // --- two changes in the same moment
            const HAD = [{ uid: '10101', label: 'Old', pkg: 'p.old' }, { uid: '10102', label: 'Other', pkg: 'p.other' }];
            const reset = () => phone.reset({ packages: now(LIST), saved: HAD, driver: ['10101', '10102'] });
            const twoSaved = async () => { reset(); return openPage({ list: LIST }); };
            const again = async (p) => { reset(); await p.pull('.page-container'); need(p.cards().join() === '10101,10102', `cards at the start: ${p.cards()}`); };
            const same = (want, p, uids, when) => want([phone.driver(), phone.saved().map((a) => String(a.uid)).sort(), p.cards()], [uids, uids, uids], `driver, file and cards ${when}`);
            for (const several of [false, true]) await row(`exclusion deleted while ${several ? 'several apps are' : 'an app is'} added: it does not come back`, async (want) => {
                // in every moment between the tap and the end
                const p = await twoSaved();
                for (let moment = 0, over = false; !over; moment++) {
                    await again(p);
                    await p.picker();
                    if (several) { await p.hold('p.bank'); p.tap('p.two'); p.press('#modal-fab-action'); } else p.tap('p.bank');
                    for (let i = 0; i < moment && !over; i++) over = !await p.step();
                    p.del('10101'); await p.idle();
                    same(want, p, ['10102'].concat(several ? ['10222'] : [], '10234'), `after a delete ${moment} steps into the add`);
                }
            });
            await row('uids cleared while several apps are added: none of them comes back', async (want) => {
                // the add was asked for first: it is done first, whatever it has to look up
                const p = await twoSaved();
                for (let moment = 0, over = false; !over; moment++) {
                    await again(p);
                    await p.picker(); await p.hold('p.bank'); p.tap('p.two'); p.press('#modal-fab-action');
                    for (let i = 0; i < moment && !over; i++) over = !await p.step();
                    p.press('#btn-clear-uids-only'); await p.idle();
                    same(want, p, [], `after a clear ${moment} steps into the add`);
                }
            });
            await row('app added while an exclusion is deleted: both are done', async (want) => {
                const p = await twoSaved();
                for (let moment = 0, over = false; !over; moment++) {
                    await again(p);
                    p.del('10101');
                    for (let i = 0; i < moment && !over; i++) over = !await p.step();
                    p.press('#fab-add-exclusion');
                    await p.until(() => p.rows().length, 'the list of apps');
                    p.tap('p.bank'); await p.idle();
                    same(want, p, ['10102', '10234'], `after an add ${moment} steps into the delete`);
                }
            });
            await row('two apps added one right after the other: both are excluded, saved and shown', async (want) => {
                const p = await twoSaved();
                await p.picker(); p.tap('p.bank');
                p.press('#fab-add-exclusion'); await p.until(() => p.rows().length, 'the list of apps'); p.tap('p.two');
                await p.idle();
                same(want, p, ['10101', '10102', '10222', '10234'], 'after both');
            });
            await row('two exclusions deleted at once: both are gone and the empty list says so', async (want) => {
                const p = await twoSaved();
                p.del('10101'); p.del('10102'); await p.idle();
                same(want, p, [], 'after both');
                need(p.$('#exclusions-list').textContent.includes(en.no_exclusions_yet), `the list shows ${js(p.$('#exclusions-list').textContent)}`);
            });
            await row('exclusion whose delete cannot be saved: an error, its card stays and can be used', async (want) => {
                const p = await twoSaved();
                phone.full(); p.toasts.length = 0;
                p.del('10101'); await p.idle();
                want(says(p, 'error_unblocking'), true, `an error among ${js(p.toasts)}`);
                same(want, p, ['10101', '10102'], 'after the failed delete');
                const { opacity, pointerEvents } = p.card('10101').style;
                need(opacity !== '0.5' && pointerEvents !== 'none', 'the card stays switched off');
                fs.rmSync(at('bin/base64'));
                p.del('10101'); await p.idle();
                same(want, p, ['10102'], 'after the second delete');
            });

            // --- rows with a name of their own in the output of tests/run.sh, which reads the lines "row-ok" and "row-bad"
            {
                const named = async (name, body) => {
                    let bad = '';
                    try { await body((got, want, what) => { if (js(got) !== js(want)) throw new Error(`${what}: ${js(got)}, want ${js(want)}`); }); } catch (e) { bad = e.message; }
                    console.log(bad ? `row-bad ${name}: ${bad.replace(/\n/g, ' ')}` : `row-ok ${name}`);
                };
                const TITLE = en.block_isolated_uids, BANK = en.blocked.replace('{{name}}', 'Bank (UID: 10234)');
                const visit = async ({ blocking = 0, store = {}, ...more } = {}) => { phone.reset({ packages: now(LIST), ...more }); phone.isolated(blocking); return openPage({ list: LIST, store }); };
                // what the page says while act runs: its messages and every text that was not there before. The switch itself does not count
                const texts = (p) => p.$('body').all().filter((n) => n.text && !n.closest('#setting-isolated-card')).map((n) => n.text);
                const saidBy = async (p, act) => { const before = texts(p); await act(); return p.toasts.concat(texts(p).filter((t) => !before.includes(t))); };
                const naming = (said, title = TITLE) => said.filter((t) => t.toLowerCase().includes(title.toLowerCase()));
                const ADD = { 'one app': (p) => p.add('p.bank'), 'several apps': (p) => p.addAll(['p.bank'], ['p.two']) };
                const DONE = { 'one app': [BANK, ['10234']], 'several apps': [en.apps_added.replace('{{count}}', '2'), ['10222', '10234']] };
                // the app is excluded, saved and shown, and the page says it as ever
                const done = (want, p, how, when = '') => {
                    const [text, uids] = DONE[how];
                    want([phone.driver(), phone.saved().map((a) => a.uid).sort(), p.cards()], [uids, uids, uids], `driver, file and cards${when}`);
                    need(p.toasts.some((t) => t.includes(text)), `"${text}" is not among ${js(p.toasts)}${when}`);
                    need(!says(p, 'error_blocking') && !says(p, 'blocked_saved'), `the page says ${js(p.toasts)}${when}`);
                };

                // the exclusion list and a power cut
                await named('a power cut right after the exclusion list was replaced leaves a list, whatever the change was', async () => {
                    const change = { ...ADD, 'an exclusion deleted': async (p) => { p.del('10101'); await p.idle(); },
                        'uids cleared': async (p) => { p.press('#btn-clear-uids-only'); await p.idle(); }, 'everything cleared': async (p) => { p.press('#btn-clear-all'); await p.idle(); } };
                    const lost = [];
                    for (const [what, act] of Object.entries(change)) {
                        const p = await visit({ saved: HAD, driver: ['10101', '10102'] }), before = phone.text();
                        phone.tool('mv', MV);
                        await act(p);
                        need(phone.text() !== before && readLines('cuts').length, `${what}: the list was not replaced`);
                        if (readLines('cuts').includes('lost')) lost.push(what);
                    }
                    need(!lost.length, `the new list is not on the disk when it replaces the old one: ${lost.join(', ')}`);
                });
                await named('an exclusion list that cannot replace the old one: every change says so and the old list stays', async (want) => {
                    const change = { ...ADD, 'an exclusion deleted': async (p) => { p.del('10101'); await p.idle(); },
                        'uids cleared': async (p) => { p.press('#btn-clear-uids-only'); await p.idle(); }, 'everything cleared': async (p) => { p.press('#btn-clear-all'); await p.idle(); } };
                    for (const [what, act] of Object.entries(change)) {
                        const p = await visit({ saved: HAD, driver: ['10101', '10102'] });
                        phone.tool('mv', MV_FAILS); p.toasts.length = 0;
                        await act(p);
                        want([phone.saved(), fs.readdirSync(at('adb/nomount'))], [HAD, ['.exclusion_list.json']], `${what}: the list and the files beside it`);
                        need(['error_blocking', 'error_unblocking', 'save_failed'].some((k) => says(p, k)), `${what}: the page says ${js(p.toasts)}`);
                        need(!p.toasts.some((t) => [BANK, DONE['several apps'][0], en.clear_uids_done, en.clear_all_done].includes(t)), `${what}: the page says ${js(p.toasts)}`);
                    }
                });
                await named('sync fails or is not there: what the page says fits the list, which is the old or the new one', async (want) => {
                    for (const code of [1, 127]) for (const [how, act] of Object.entries(ADD)) {
                        const p = await visit({ saved: HAD, driver: ['10101', '10102'] });
                        phone.tool('sync', `#!/bin/sh\nexit ${code}\n`);
                        await act(p);
                        const all = HAD.map((a) => a.uid).concat(how === 'one app' ? ['10234'] : ['10234', '10222']);
                        want(phone.saved().map((a) => a.uid), says(p, 'error_blocking') ? ['10101', '10102'] : all, `${how}, sync ends with ${code}, the page says ${js(p.toasts)}: the list`);
                        want(fs.readdirSync(at('adb/nomount')), ['.exclusion_list.json'], 'files');
                    }
                });
                await named('the last exclusion deleted, uids cleared, everything cleared: the saved list is [], and an app can be added again', async (want) => {
                    for (const end of [(p) => p.del('10101'), (p) => p.press('#btn-clear-uids-only'), (p) => p.press('#btn-clear-all')]) {
                        const p = await visit({ saved: HAD.slice(0, 1), driver: ['10101'] });
                        end(p); await p.idle();
                        want([phone.text().trim(), phone.driver(), p.cards()], ['[]', [], []], 'file, driver and cards');
                        await p.add('p.bank');
                        done(want, p, 'one app');
                    }
                });
                await named('app names with quotes, brackets and other alphabets: saved as they are, also after the next change', async (want) => {
                    const NAMES = ['a "q" \'s\' [x] {y} \\ `z` $(touch pwned)', '[]', '"},{"uid":"5', 'Größe Банк 銀行 بنك ব্যাংক 🏦', ' %s\t\\n '];
                    const apps = NAMES.map((n, i) => [0, `p.n${i}`, 10500 + i, n]);
                    phone.reset({ packages: now(apps) });
                    const p = await openPage({ list: apps });
                    await p.add('p.n0');
                    await p.addAll(...apps.slice(1).map((a) => [a[1]]));
                    want(phone.saved().map((a) => [a.uid, a.label]), apps.map((a) => [String(a[2]), a[3]]), 'saved');
                    p.del('10501'); await p.idle();
                    want(phone.saved().map((a) => a.label), NAMES.filter((_, i) => i !== 1), 'saved after a delete');
                    want(fs.existsSync(at('pwned')), false, 'command in a name was run');
                });

                // isolated processes of an excluded app: they are open while the switch is off, and the page says so
                for (const [how, act] of Object.entries(ADD)) await named(`${how} excluded while "${TITLE}" is off: the page names the switch`, async () => {
                    const p = await visit(), said = await saidBy(p, () => act(p));
                    need(naming(said).length, `the page says ${js(p.toasts)}`);
                });
                await named(`a uid typed by hand excluded while "${TITLE}" is off: the page names the switch`, async () => {
                    const p = await visit(), said = await saidBy(p, () => p.manual('10234'));
                    need(naming(said).length, `the page says ${js(p.toasts)}`);
                });
                await named(`"${TITLE}" turned off after the page was opened: the next excluded app brings the message`, async () => {
                    const p = await visit({ blocking: 1 });
                    phone.isolated(0);
                    const said = await saidBy(p, () => p.add('p.bank'));
                    need(naming(said).length, `the page says ${js(p.toasts)}`);
                });
                await named(`the message on "${TITLE}" is in the language of the page and has the name the switch has there`, async () => {
                    const locales = fs.readdirSync(path.join(webroot, 'locales')).map((f) => f.replace(/\.json$/, '')), rest = {}, bad = [];
                    for (const l of ['en', ...locales.filter((x) => x !== 'en')]) {
                        const title = JSON.parse(fs.readFileSync(path.join(webroot, 'locales', `${l}.json`), 'utf8')).block_isolated_uids;
                        const p = await visit({ store: { nm_locale: l } }), said = naming(await saidBy(p, () => p.add('p.bank')), title);
                        rest[l] = said.map((t) => t.toLowerCase().split(title.toLowerCase()).join('')).join();
                        if (!said.length) bad.push(`${l}: no message`); else if (l !== 'en' && rest[l] === rest.en) bad.push(`${l}: in English`);
                    }
                    need(!bad.length, bad.join(', '));
                });
                for (const [how, act] of Object.entries(ADD)) {
                    await named(`${how} excluded while "${TITLE}" is off: "${en.blocked.split(':')[0]}" is said as ever and the switch stays off`, async (want) => {
                        const p = await visit();
                        await act(p);
                        done(want, p, how);
                        want([phone.blocking(), readLines('nm.log').filter((l) => /^uid block_isolated ./.test(l))], [['0', false], []], 'switch, its boot marker and what nm was told');
                    });
                    await named(`${how} excluded while "${TITLE}" is on, also when it was turned on after the page was opened: no message on it`, async (want) => {
                        for (const at0 of [1, 0]) {
                            const p = await visit({ blocking: at0 });
                            phone.isolated(1);
                            want(naming(await saidBy(p, () => act(p))), [], `messages on the switch, ${at0} when the page was opened`);
                            done(want, p, how);
                            want(phone.blocking()[0], '1', 'switch');
                        }
                    });
                    await named(`${how} excluded with a driver that gives no answer to block_isolated: excluded, and no message on the switch`, async (want) => {
                        for (const blocking of ['refused', 'silent']) {
                            const p = await visit({ blocking });
                            want(naming(await saidBy(p, () => act(p))), [], `messages on the switch, answer ${blocking}`);
                            done(want, p, how, `, answer ${blocking}`);
                        }
                        const p = await visit();
                        phone.dead();
                        want(naming(await saidBy(p, () => act(p))), [], 'messages on the switch, driver gone');
                        want(says(p, 'blocked_saved'), true, `"saved, not active" among ${js(p.toasts)}`);
                    });
                }
                await named(`an exclusion deleted or all of them cleared while "${TITLE}" is off: no message on it`, async (want) => {
                    const change = { 'one of two deleted': [HAD, (p) => p.del('10101'), ['10102']], 'the last one deleted': [HAD.slice(0, 1), (p) => p.del('10101'), []],
                        'uids cleared': [HAD, (p) => p.press('#btn-clear-uids-only'), []], 'everything cleared': [HAD, (p) => p.press('#btn-clear-all'), []] };
                    for (const [what, [saved, act, left]] of Object.entries(change)) {
                        const p = await visit({ saved, driver: saved.map((a) => a.uid) });
                        p.toasts.length = 0;
                        want(naming(await saidBy(p, async () => { act(p); await p.idle(); })), [], `${what}: messages on the switch`);
                        want(phone.driver(), left, `${what}: driver`);
                    }
                });
                await named(`an app that could not be excluded while "${TITLE}" is off: the page says the error and nothing on the switch`, async (want) => {
                    const fails = async (what, saved, act, full) => {
                        const p = await visit({ saved, driver: saved ? HAD.map((a) => a.uid) : [] }), before = phone.text();
                        if (full) phone.full();
                        const said = await saidBy(p, () => act(p));
                        want([says(p, 'error_blocking'), phone.driver().includes('10234'), phone.text()], [true, false, before], `${what}: error, excluded in the driver, file`);
                        want(naming(said), [], `${what}: messages on the switch`);
                    };
                    const all = { ...ADD, 'a uid typed by hand': (p) => p.manual('10234') };
                    for (const [how, act] of Object.entries(all)) await fails(`${how}, the list cannot be read`, '', act);
                    await fails('several apps, the list cannot be written', HAD, ADD['several apps'], true);
                });
                await named(`the answer on "${TITLE}" comes three seconds late: the app is excluded, and the next one as well`, async (want) => {
                    phone.reset({ packages: now(LIST) });
                    const p = await openPage({ list: LIST, look: { apps: true, slow: /block_isolated/ } });
                    await p.add('p.bank');
                    done(want, p, 'one app');
                    await p.picker(); p.tap('p.two'); await p.wait(1000);
                    p.press('#fab-add-exclusion'); await p.until(() => p.rows().length, 'the list of apps'); p.tap('p.three'); await p.idle();
                    want([phone.driver(), phone.saved().map((a) => a.uid)], [['10222', '10234', '10333'], ['10234', '10222', '10333']], 'driver and file after three');
                });
                await named(`"${TITLE}" turned on in the settings while an app is added: both are done, in every moment`, async (want) => {
                    for (let moment = 0, over = false; !over; moment++) {
                        const p = await visit();
                        await p.picker(); p.toasts.length = 0; p.tap('p.bank');
                        for (let i = 0; i < moment && !over; i++) over = !await p.step();
                        p.flip('#setting-isolated', true); await p.idle();
                        done(want, p, 'one app', `, switched ${moment} steps into the add`);
                        want([phone.blocking(), p.$('#setting-isolated input').checked], [['1', true], true], `switch, boot marker and what the page shows, ${moment} steps into the add`);
                    }
                });
                await named('an app excluded in Safe Mode: excluded and saved, Safe Mode stays on', async (want) => {
                    const p = await visit(), flag = at('adb/nomount/disable');
                    p.flip('#setting-safemode', true); await p.idle();
                    need(fs.existsSync(flag), 'the switch did not turn Safe Mode on');
                    await p.add('p.bank');
                    done(want, p, 'one app');
                    want([fs.existsSync(flag), phone.blocking()], [true, ['0', false]], 'Safe Mode and the isolated switch');
                });
            }

            // --- the search field
            const LONG = LIST.concat(Array.from({ length: 450 }, (_, i) => [0, `z.filler${i}`, 12000 + i, `Filler ${i}`]));
            const loading = { 'older manager whose list comes late': { list: LIST, legacy: true, late: true }, 'list of several hundred apps': { list: LONG } };
            for (const [name, options] of Object.entries(loading)) {
                const open = async () => {
                    phone.reset({ packages: now(options.list) });
                    const p = await openPage(options);
                    if (options.late) p.lateFor(1200);
                    p.press('#fab-add-exclusion'); await settled();
                    need(!p.rows().length, 'the list is there at once');
                    return p;
                };
                await row(`text typed while the apps load (${name}): the list is drawn with it`, async (want) => {
                    const p = await open();
                    p.type('Two'); await p.idle();
                    want(p.$('#app-search-input').value, 'Two', 'text in the field');
                    want([...new Set(p.names())], ['p.two'], 'apps shown');
                });
                await row(`text typed and taken back while the apps load (${name}): the whole list is drawn`, async (want) => {
                    const p = await open();
                    p.type('Two'); p.type(''); await p.idle();
                    want(p.rows().length, Math.min(25, options.list.length), 'rows');
                });
                await row(`picker closed while the apps load and opened again (${name}): the whole list and an empty field`, async (want) => {
                    const p = await open();
                    p.type('Two'); p.press('#btn-close-modal'); await p.wait(300);
                    p.press('#fab-add-exclusion'); await p.idle();
                    want([p.$('#app-search-input').value, p.rows().length], ['', Math.min(25, options.list.length)], 'text in the field and rows');
                });
            }
            const early = { 'text typed': (p) => p.type('Two'), 'system apps switched on': (p) => { const sw = p.$('#switch-system-apps input'); sw.checked = true; sw.fire('change'); } };
            for (const [name, act] of Object.entries(early)) await row(`${name} while the apps load: the picker does not say that there are none`, async () => {
                phone.reset({ packages: now(LIST) });
                const p = await openPage({ list: LIST, legacy: true, late: true });
                p.lateFor(1200);
                p.press('#fab-add-exclusion'); await settled();
                act(p);
                while (!p.rows().length) {
                    need(!p.$('#app-list-container').textContent.includes(en.no_apps_found), `"${en.no_apps_found}" is shown before the list is there`);
                    if (!await p.step()) throw new Error('the list never comes');
                }
            });
            await row('search after the list is there: name or package, in any case, and the next visit starts empty', async (want) => {
                phone.reset({ packages: now(LIST) });
                const p = await openPage({ list: LIST });
                await p.picker();
                p.type('tHr'); await p.idle();
                want(p.names(), ['p.three'], 'found by name');
                p.type('BANK.B'); await p.idle();
                want(p.names(), ['p.bank.beta', 'p.bank.beta'], 'found by package');
                p.type('nothing like it'); await p.idle();
                want([p.names(), p.$('#app-list-container').textContent.includes(en.no_apps_found)], [[], true], 'found nothing and says so');
                p.press('#btn-close-modal'); await p.idle(); await p.picker();
                want([p.$('#app-search-input').value, p.rows().length], ['', LIST.length], 'text in the field and rows on the next visit');
            });
            await row('system apps switch and pull to refresh keep the search text; a new app is in the list after the pull', async (want) => {
                const list = LIST.concat([[0, 'p.two.system', 1001, 'Two System', true]]);
                phone.reset({ packages: now(list) });
                const p = await openPage({ list });
                await p.picker();
                p.type('two'); await p.idle();
                want([...new Set(p.names())], ['p.two'], 'without system apps');
                const sw = p.$('#switch-system-apps input');
                sw.checked = true; sw.fire('change'); await p.idle();
                want([...new Set(p.names())], ['p.two', 'p.two.system'], 'with system apps');
                p.list = list.concat([[0, 'p.two.new', 10777, 'Two New']]); phone.install(now(p.list));
                await p.pull();
                want([...new Set(p.names())].sort(), ['p.two', 'p.two.new', 'p.two.system'], 'after the pull');
            });

            // --- a text of the page is in every language file ("loading" and "save_failed" are known to be missing)
            for (const f of fs.readdirSync(path.join(webroot, 'locales'))) {
                const loc = JSON.parse(fs.readFileSync(path.join(webroot, 'locales', f), 'utf8'));
                const missing = Object.keys(en).filter((k) => !loc[k] && !['loading', 'save_failed'].includes(k));
                if (missing.length) fail(`texts missing from locales/${f}: ${missing.join(' ')}`);
            }

            // --------------------------------------------------------------------------------------------------------
            // The look of the page: the colour of the wallpaper, the stored theme, the language and the colour dialog.
            // Each row looks at what a person sees (colours painted one after the other, texts, messages) and at what the
            // next opening finds (theme.json and the storage of the page).
            // cmd overlay lookup (OverlayManagerShellCommand.runLookup) prints a colour as #aarrggbb; a resource that is not
            // there, as before Android 12, is an error on stderr with status 1, a service that does not run ends cmd with 20.
            // The wallpaper has the same colour in every shade, so it does not matter which one the page asks for
            fs.writeFileSync(at('bin/getprop'), '#!/bin/sh\nx=; [ "$1" != ro.build.version.sdk ] || read -r x < "$T/sdk"\necho "$x"\n', { mode: 0o755 });
            fs.writeFileSync(at('bin/cmd'), `#!/bin/sh
[ "$1" = package ] && { shift; exec pm "$@"; }
[ "$1 $2" = "overlay lookup" ] || exit 20
read -r c < "$T/wallpaper"
case $c in
stopped) echo "cmd: Can't find service: overlay" >&2; exit 20 ;;
unknown) echo "Error: failed to get the resource $4" >&2; exit 1 ;;
esac
echo "$c"
`, { mode: 0o755 });
            const THEME = at('adb/nomount/theme.json'), BLUE = '#ff1e88e5', GREEN = '#ff2e7d32';
            const wallpaper = (colour, sdk = 34) => { fs.writeFileSync(at('wallpaper'), `${colour}\n`); fs.writeFileSync(at('sdk'), `${sdk}\n`); };
            // isolated processes are blocked, so an app that is added brings its own message only
            const fresh = (colour = BLUE) => { phone.reset({ packages: now(LIST) }); phone.isolated(1); wallpaper(colour); };
            const visit = (look = {}, store = {}) => openPage({ list: LIST, store, look });
            const last = (p) => p.$('html').style['--md-sys-color-primary'], attr = (p, k) => p.$('html').attrs[k];
            const asked = (p) => p.cmds.filter((c) => c.includes('overlay lookup')).length;
            const inFile = () => (fs.existsSync(THEME) ? JSON.parse(fs.readFileSync(THEME, 'utf8')) : null);
            const low = (s) => String(s ?? '').toLowerCase();

            // what a page that never saw another colour looks like
            const looks = {};
            for (const [name, themes, colour, options] of [['blue', ['light', 'dark', 'amoled'], BLUE, {}], ['green', ['light', 'dark', 'amoled'], GREEN, {}], ['built-in', ['light', 'dark'], 'stopped', {}],
                ['manager', ['light'], BLUE, { colors: { '--primary': '#8e24aa' } }], ['manager, other', ['light'], BLUE, { colors: { '--primary': '#e64a19' } }]]) {
                looks[name] = {};
                for (const theme of themes) { fresh(colour); looks[name][theme] = last(await visit(options, { nm_theme: theme })); }
            }
            if (new Set(Object.values(looks).map((l) => l.light)).size !== 5) fail(`the colours of fresh pages: ${js(looks)}`);

            // --- Material You: the colour of the wallpaper when the manager gives the page none
            for (const theme of ['light', 'dark', 'amoled']) await row(`new wallpaper, theme ${theme}: the next opening starts with the stored colour and ends with the new one`, async (want) => {
                fresh(BLUE);
                const { store } = await visit({}, { nm_theme: theme });
                wallpaper(GREEN);
                const p = await visit({}, store);
                want(p.painted, [looks.blue[theme], looks.green[theme]], 'colours shown');
                want(p.toasts, [], 'messages');
            });
            await row('new wallpaper: the opening after the one that found it has it from the first moment on, even when Android does not answer', async (want) => {
                fresh(BLUE);
                const { store } = await visit();
                wallpaper(GREEN);
                await visit({}, store);
                wallpaper('stopped');
                want((await visit({}, store)).painted, [looks.green.light], 'colours shown');
            });
            await row('new wallpaper while the page is open and Material You switched off and on: the next opening has the new colour', async (want) => {
                fresh(BLUE);
                const p = await visit();
                wallpaper(GREEN);
                await p.tab('view-options');
                p.flip('#setting-material', false); await p.idle();
                p.flip('#setting-material', true); await p.idle();
                want(last(await visit({}, p.store)), looks.green.light, 'colour shown');
            });
            await row('manager that gives no colours any more: the colour of the wallpaper is taken over', async (want) => {
                fresh(GREEN);
                const { store } = await visit({ colors: { '--primary': '#8e24aa' } });
                want(last(await visit({}, store)), looks.green.light, 'colour shown');
            });
            await row('first opening without any setting: the colour of the wallpaper, system theme, no message', async (want) => {
                fresh(BLUE);
                const p = await visit();
                want([last(p), attr(p, 'data-theme'), attr(p, 'data-material'), p.toasts], [looks.blue.light, 'system', 'true', []], 'colour, theme, Material You and messages');
            });
            await row('same wallpaper as before: the stored colour from the first moment on and no other', async (want) => {
                fresh(BLUE);
                const { store } = await visit();
                want((await visit({}, store)).painted, [looks.blue.light], 'colours shown');
            });
            const silent = { 'overlay service not running': ['stopped'], 'Android before the colour resources': ['unknown', 30], 'resource not there': ['unknown'], 'empty answer': [''],
                'gray wallpaper': ['#ff7f8081'], 'black': ['#ff000000'], 'white': ['#ffffffff'], 'answer that never comes': [GREEN, 34, /overlay lookup/] };
            for (const [name, [answer, sdk, lost]] of Object.entries(silent)) await row(`no colour from Android (${name}): the stored one stays, without one the built-in; the theme can be changed`, async (want) => {
                for (const [store, colour] of [[{ nm_seed_cache: '#1e88e5' }, 'blue'], [{}, 'built-in']]) {
                    fresh(); wallpaper(answer, sdk);
                    const p = await visit({ lost }, store);
                    want([p.painted, p.toasts], [[looks[colour].light], []], 'colours shown and messages');
                    need(asked(p) <= 4, `Android was asked ${asked(p)} times`);
                    p.choose('#theme-select-menu', en.theme_dark); await p.idle();
                    want([last(p), inFile()?.theme, p.toasts], [looks[colour].dark, 'dark', []], 'colour, saved theme and messages after a change of the theme');
                }
            });
            await row('stored colour that is none: the colour of the wallpaper is taken', async (want) => {
                for (const text of ['red', '', '#12345', '#1234567']) {
                    fresh(GREEN);
                    want(last(await visit({}, { nm_seed_cache: text })), looks.green.light, `colour shown with "${text}" stored`);
                }
            });
            await row('manager that gives colours: they are shown from the first moment on, whatever is stored and on the wall, and Android is not asked', async (want) => {
                fresh(GREEN);
                const store = { nm_seed_cache: '#1e88e5' };
                const p = await visit({ colors: { '--primary': '#8e24aa' } }, store);
                want([p.painted, asked(p)], [[looks.manager.light], 0], 'colours shown and questions to Android');
                const q = await visit({ colors: { '--primary': '#e64a19' } }, store);
                want([q.painted, asked(q)], [[looks['manager, other'].light], 0], 'colours shown and questions after the manager changed its colour');
            });
            await row('Material You off: the own colour from the first moment on, a new wallpaper changes nothing and Android is not asked', async (want) => {
                fresh(GREEN);
                const p = await visit({}, { nm_material: 'false', nm_custom_color: '#3a7bd5', nm_seed_cache: '#1e88e5' });
                want([p.painted.length, asked(p), p.$('html').style['--nm-custom-color']], [1, 0, '#3a7bd5'], 'number of colours, questions to Android and own colour');
            });
            for (const [name, stored] of [['first opening', {}], ['new wallpaper', { nm_seed_cache: '#1e88e5' }]]) {
                await row(`Material You switched off before Android has answered (${name}): the own colour stays`, async (want) => {
                    fresh(GREEN);
                    const p = await visit({ slow: /overlay lookup/, during: (page) => page.flip('#setting-material', false) }, { ...stored, nm_custom_color: '#3a7bd5' });
                    const own = await visit({}, { nm_material: 'false', nm_custom_color: '#3a7bd5' });
                    want([attr(p, 'data-material'), last(p), inFile()?.material], ['false', last(own), false], 'Material You, colour shown and saved switch');
                });
                await row(`theme changed before Android has answered (${name}): it stays, and it is saved`, async (want) => {
                    fresh(BLUE);
                    const p = await visit({ slow: /overlay lookup/, during: (page) => page.choose('#theme-select-menu', en.theme_dark) }, { ...stored });
                    want([attr(p, 'data-theme'), last(p), inFile()?.theme], ['dark', looks.blue.dark, 'dark'], 'theme, colour shown and saved theme');
                });
            }
            await row('the system goes dark and light again while the page is open: the colour of the wallpaper in both', async (want) => {
                fresh(BLUE);
                const p = await visit();
                p.setNight(true); await p.idle();
                want([attr(p, 'data-scheme'), last(p)], ['dark', looks.blue.dark], 'at night');
                p.setNight(false); await p.idle();
                want([attr(p, 'data-scheme'), last(p)], ['light', looks.blue.light], 'by day');
            });
            await row('storage of the page lost, theme file of an older version there: its theme, and the colour the wallpaper has now', async (want) => {
                fresh(GREEN);
                fs.writeFileSync(THEME, js({ theme: 'dark', material: true, color: '#6750a4', expressive: true, seed: '#1e88e5' }));
                const p = await visit();
                want([attr(p, 'data-theme'), last(p)], ['dark', looks.green.dark], 'theme and colour shown');
            });
            await row('opened with a full disk and a new wallpaper: no message, nobody changed anything', async (want) => {
                fresh(GREEN); phone.full();
                want((await visit({}, { nm_seed_cache: '#1e88e5' })).toasts, [], 'messages');
            });

            // --- the theme is saved in a file, which wins at the next opening
            const dialog = async (p) => { p.press('#custom-color-card'); await p.idle(); p.press('#btn-adv-color-open'); await p.idle(); };
            const done = async (p) => { p.press('#btn-adv-color-accept'); await p.idle(); p.press('#btn-color-presets-close'); await p.idle(); };
            const OWN = { nm_material: 'false', nm_custom_color: '#ff0000' };
            const changes = {
                'theme': [(p) => p.choose('#theme-select-menu', en.theme_dark), { theme: 'dark' }],
                'Material You': [(p) => p.flip('#setting-material', true), { material: true }],
                'expressive palette': [(p) => p.flip('#setting-expressive', false), { expressive: false }],
                'preset colour': [async (p) => { p.press('#custom-color-card'); await p.idle(); p.$('#color-presets-grid .preset-swatch').fire('click'); }, { color: '#ba1a1a' }],
                'typed colour': [async (p) => { await dialog(p); p.hex('008000'); await done(p); }, { color: '#008000' }],
            };
            const settings = async (store, look) => { const p = await visit(look, store); await p.tab('view-options'); p.toasts.length = 0; return p; };
            for (const [name, [change]] of Object.entries(changes)) await row(`${name} changed with a full disk: the page says that it was not saved`, async (want) => {
                fresh();
                const p = await settings({ ...OWN });
                phone.full();
                await change(p); await p.idle();
                want(says(p, 'save_failed'), true, `"${en.save_failed}" among ${js(p.toasts)}`);
            });
            // whether a change that was not saved is kept or taken back: the settings show what the page looks like
            for (const [name, [change]] of Object.entries(changes)) await row(`${name} changed with a full disk: the switches, the menu and the colour beside the setting still fit the look of the page`, async (want) => {
                fresh();
                const p = await settings({ ...OWN });
                phone.full();
                await change(p); await p.idle();
                const material = attr(p, 'data-material') === 'true', [r, g, b] = [1, 3, 5].map((i) => p.$('html').style['--md-sys-color-surface'].slice(i, i + 2));
                want([p.$('#setting-material input').checked, p.$('#custom-color-card').style.display === 'none'], [material, material], 'Material You: switch on, own colour hidden');
                want(p.$('#setting-expressive input').checked, !(r === g && g === b), 'expressive palette: switch on');
                want(p.$('#theme-select-value').textContent, en[`theme_${attr(p, 'data-theme')}`], 'theme in the menu');
                if (!material) want(low(p.$('#custom-color-indicator').style.backgroundColor), low(p.$('html').style['--nm-custom-color']), 'colour beside the setting');
            });
            await row('theme changed while the data folder cannot be made: the page says that it was not saved', async (want) => {
                fresh();
                const p = await settings({});
                fs.rmSync(at('adb/nomount'), { recursive: true }); fs.writeFileSync(at('adb/nomount'), '');
                p.choose('#theme-select-menu', en.theme_dark); await p.idle();
                want(says(p, 'save_failed'), true, `"${en.save_failed}" among ${js(p.toasts)}`);
            });
            for (const [name, [change, saved]] of Object.entries(changes)) await row(`${name} changed: saved without a message, and the next opening shows it even without the storage of the page`, async (want) => {
                fresh();
                const p = await settings({ ...OWN });
                await change(p); await p.idle();
                want(p.toasts, [], 'messages');
                want(inFile(), { ...inFile(), theme: 'system', material: false, color: '#ff0000', expressive: true, ...saved }, 'theme file');
                const q = await visit();
                want([attr(q, 'data-theme'), attr(q, 'data-material'), last(q)], [attr(p, 'data-theme'), attr(p, 'data-material'), last(p)], 'theme, Material You and colour');
            });
            await row('theme change that failed: the old file stays whole, and the next change with space again is saved without a message', async (want) => {
                fresh();
                const p = await settings({});
                p.choose('#theme-select-menu', en.theme_dark); await p.idle();
                const before = fs.readFileSync(THEME, 'utf8');
                phone.full();
                p.choose('#theme-select-menu', en.theme_light); await p.idle();
                want([fs.readFileSync(THEME, 'utf8'), fs.readdirSync(at('adb/nomount'))], [before, ['theme.json']], 'theme file and files in the folder');
                fs.rmSync(at('bin/base64')); p.toasts.length = 0;
                p.choose('#theme-select-menu', en.theme_amoled); await p.idle();
                want([inFile().theme, attr(p, 'data-theme'), p.toasts], ['amoled', 'amoled', []], 'saved theme, theme shown and messages');
            });
            await row('two theme changes right after each other: the last one is shown and saved', async (want) => {
                fresh();
                const p = await settings({});
                p.choose('#theme-select-menu', en.theme_dark); p.choose('#theme-select-menu', en.theme_amoled); await p.idle();
                want([inFile().theme, attr(p, 'data-theme'), p.toasts], ['amoled', 'amoled', []], 'saved theme, theme shown and messages');
            });
            await row('page closed right after a theme change: the next opening shows it', async (want) => {
                fresh();
                const p = await settings({});
                p.choose('#theme-select-menu', en.theme_dark); p.left = 0;
                want(attr(await visit({}, p.store), 'data-theme'), 'dark', 'theme');
            });
            await row('theme changed before the stored one was read: the change stays and is saved', async (want) => {
                fresh();
                fs.writeFileSync(THEME, js({ theme: 'light', material: false, color: '#ff0000', expressive: true, seed: null }));
                const p = await visit({ slow: /cat .*theme\.json/, during: (page) => page.choose('#theme-select-menu', en.theme_dark) });
                want([attr(p, 'data-theme'), inFile().theme], ['dark', 'dark'], 'theme shown and saved');
            });
            for (const [name, text, theme, colour] of [
                ['file without the newer settings', js({ theme: 'dark', material: false, color: '#ff8800' }), 'dark', '#ff8800'],
                ['no file, only the storage of the page', null, 'amoled', '#ff0000'],
                ['file with a theme this version does not know', js({ theme: 'sepia', material: false }), 'amoled', '#ff0000'],
                ['file that was cut off', '{"theme": "da', 'amoled', '#ff0000'],
                ['empty file', '', 'amoled', '#ff0000']]) await row(`theme of an older version, ${name}: it is kept, without a message and without a change of the file`, async (want) => {
                fresh();
                if (text !== null) fs.writeFileSync(THEME, text);
                const p = await settings({ ...OWN, nm_theme: 'amoled' });
                want([attr(p, 'data-theme'), attr(p, 'data-material'), p.$('html').style['--nm-custom-color'], p.toasts], [theme, 'false', colour, []], 'theme, Material You, own colour and messages');
                want(fs.existsSync(THEME) ? fs.readFileSync(THEME, 'utf8') : null, text, 'theme file');
            });

            // --- the language
            const NAMES = new Function(pick(/const LOCALE_NAMES = [\s\S]*?\n};\n/) + 'return LOCALE_NAMES;')();
            const texts = Object.fromEntries(Object.keys(NAMES).map((l) => [l, JSON.parse(fs.readFileSync(path.join(webroot, 'locales', `${l}.json`), 'utf8'))]));
            const speak = async (p, l) => { p.choose('#lang-select-menu', NAMES[l]); await p.idle(); };
            const title = (p) => p.$('#top-app-bar-title').textContent;
            // the bar is only seen once the page is scrolled, which draws it again
            const scrolled = async (p) => { p.$('.page-container').scrollTop = 100; p.$('.page-container').fire('scroll'); await p.idle(); return title(p); };
            const nav = (p, view) => p.$$('.nav-item').find((n) => n.dataset.target === view).querySelector('span').textContent;
            await row('language changed in the settings: the title bar is in the new language at once, also when the page is scrolled then', async (want) => {
                fresh();
                const p = await settings({}), order = [...Object.keys(NAMES).filter((l) => l !== 'en'), 'en'], got = [], bar = [];
                for (const l of order) { await speak(p, l); got.push(title(p)); bar.push(await scrolled(p)); }
                const names = order.map((l) => texts[l].nav_options);
                want(got, names, 'titles at once');
                want(bar, names, 'titles after scrolling');
            });
            for (const [how, name] of [['missing', 'is not there'], ['error', 'cannot be fetched'], ['cut', 'is cut off']]) {
                await row(`changed to a language whose file ${name}: the title bar is in English at once`, async (want) => {
                    fresh();
                    const p = await settings({ nm_locale: 'de' }, { files: (u) => (u.includes('es.json') ? how : 0) });
                    want(title(p), texts.de.nav_options, 'title before');
                    await speak(p, 'es');
                    want(title(p), en.nav_options, 'title');
                });
                await row(`opened in a language whose file ${name}: the page works and is in English`, async (want) => {
                    fresh();
                    const p = await settings({ nm_locale: 'de' }, { files: (u) => (u.includes('de.json') ? how : 0) });
                    want([title(p), nav(p, 'view-modules'), p.$('#theme-select-value').textContent], [en.nav_options, en.nav_modules, en.theme_system], 'title, tab and theme');
                    const [name, about] = ['h3', 'p'].map((t) => p.$(`#expressive-palette-card ${t}`).textContent);
                    need([name, about].every((t) => /^[A-Z][a-z]+ [^_{]+$/.test(t)), `the expressive palette is called ${js([name, about])}`);
                });
                await row(`no language file can be read (each ${name}): the page works with the texts it has itself`, async (want) => {
                    fresh();
                    const own = parse(html), p = await settings({ nm_locale: 'de' }, { files: () => how });
                    want([title(p), nav(p, 'view-modules')], [own.querySelector('#view-options .header-title').textContent, 'Modules'], 'title and tab');
                    want(p.$$('#view-options h3').map((n) => n.textContent), own.querySelectorAll('#view-options h3').map((n) => n.textContent), 'names of the settings');
                    p.choose('#theme-select-menu', 'Dark'); await p.idle();
                    want([attr(p, 'data-theme'), inFile()?.theme], ['dark', 'dark'], 'theme shown and saved');
                });
            }
            await row('language changed while no language file can be read: the title bar keeps the text of the page, also when the page is scrolled then', async (want) => {
                const text = parse(html).querySelector('#view-options .header-title').textContent;
                for (const how of ['missing', 'error', 'cut']) {
                    fresh();
                    const p = await settings({ nm_locale: 'de' }, { files: () => how });
                    await speak(p, 'es');
                    want([title(p), await scrolled(p)], [text, text], `titles at once and after scrolling, each file ${how}`);
                }
            });
            await row('tabs opened after a change of the language: title, list and tab names are in the new one, home has no title', async (want) => {
                fresh();
                const p = await settings({ nm_locale: 'de', nm_theme: 'dark' });
                want(title(p), texts.de.nav_options, 'title before');
                await speak(p, 'es');
                want([nav(p, 'view-home'), p.$('#theme-select-value').textContent, p.$('#lang-select-value').textContent], [texts.es.nav_home, texts.es.theme_dark, NAMES.es], 'tab name, theme and language shown');
                await p.tab('view-exclusions');
                want(title(p), texts.es.nav_exclusions, 'title of the exclusions');
                need(p.$('#exclusions-list').textContent.includes(texts.es.no_exclusions_yet), `the list shows ${js(p.$('#exclusions-list').textContent)}`);
                await p.tab('view-modules');
                want(title(p), texts.es.nav_modules, 'title of the modules');
                await p.tab('view-home');
                want(title(p), '', 'title at home');
                await p.tab('view-options');
                want(title(p), texts.es.nav_options, 'title of the settings');
            });
            for (const [stored, l, dir] of [['ar-dz', 'ar-dz', 'rtl'], ['ar', 'ar', 'rtl'], ['zh', 'zh', 'ltr'], ['it', 'en', 'ltr'], [null, 'en', 'ltr']])
                await row(`opened with ${stored ? `the stored language ${stored}` : 'no stored language'}: the page and its titles are in ${NAMES[l]}`, async (want) => {
                    fresh();
                    const p = await settings(stored ? { nm_locale: stored } : {});
                    want([attr(p, 'lang') ?? p.$('html').lang, p.$('html').dir, title(p), nav(p, 'view-home')], [l, dir, texts[l].nav_options, texts[l].nav_home], 'language, direction, title and tab name');
                });
            await row('two languages chosen right after each other, the first file comes last: the page is in the last one and stays so', async (want) => {
                fresh();
                const p = await settings({}, { files: (u) => (u.includes('es.json') ? 500 : 0) });
                p.choose('#lang-select-menu', NAMES.es); await p.wait(50);
                p.choose('#lang-select-menu', NAMES.de); await p.idle();
                await p.tab('view-modules');
                want([title(p), nav(p, 'view-options'), p.$('html').lang], [texts.de.nav_modules, texts.de.nav_options, 'de'], 'title, tab name and language');
                const q = await settings(p.store);
                want(title(q), texts.de.nav_options, 'title after opening again');
            });

            // --- texts that were only in English: the expressive palette and the message after several apps were added
            await row('every text that index.html names is in every language file', async () => {
                const keys = [...new Set(parse(html).querySelectorAll('[data-i18n]').map((n) => n.dataset.i18n))];
                const missing = keys.filter((k) => Object.values(texts).some((t) => !t[k]));
                need(!missing.length, `missing from language files: ${missing.join(' ')}`);
            });
            const LETTERS = { ar: /\p{Script=Arabic}/u, 'ar-dz': /\p{Script=Arabic}/u, bn: /\p{Script=Bengali}/u, ru: /\p{Script=Cyrillic}/u, zh: /\p{Script=Han}/u,
                ja: /[\p{Script=Hiragana}\p{Script=Katakana}\p{Script=Han}]/u };
            // the text with the number in it; a number is written as the language writes it, or in latin digits
            const digits = (l, n) => [...new Set([String(n), new Intl.NumberFormat(l).format(n)])];
            const times = (text, l, n) => digits(l, n).reduce((sum, d) => sum + (text.match(new RegExp(`(?<!\\p{N})${d}(?!\\p{N})`, 'gu')) || []).length, 0);
            const addThree = async (p) => {
                fresh();
                await p.addAll(['p.bank'], ['p.two'], ['p.three']);
                need(phone.driver().length === 3, `excluded in the driver: ${phone.driver()}`);
                return p.toasts[p.toasts.length - 1] ?? '';
            };
            // one page that goes from one language to the next
            let many = null;
            for (const l of Object.keys(NAMES).filter((x) => x !== 'en')) {
                await row(`expressive palette in ${NAMES[l]}: the switch and its description are in this language`, async () => {
                    const p = many ??= await settings({}, { apps: true }), own = parse(html);
                    await speak(p, l);
                    for (const tag of ['h3', 'p']) {
                        const text = p.$(`#expressive-palette-card ${tag}`).textContent;
                        need(text !== own.querySelector(`#expressive-palette-card ${tag}`).textContent && Object.values(texts[l]).includes(text), `not from the language file: ${js(text)}`);
                        need((LETTERS[l] || /\p{L}/u).test(text), `not in this language: ${js(text)}`);
                    }
                });
                await row(`several apps added in ${NAMES[l]}: the message is in this language, with the number in its place`, async () => {
                    const p = many ??= await settings({}, { apps: true });
                    await speak(p, l);
                    const text = await addThree(p);
                    need(times(text, l, 3) === 1, `the number is not in ${js(text)} once`);
                    need(!/apps added/i.test(text) && (LETTERS[l] || /\p{L}/u).test(text), `not in this language: ${js(text)}`);
                    need(Object.entries(texts[l]).some(([k, t]) => !k.startsWith('modules_') && digits(l, 3).some((d) => /{{.*}}/.test(t) && t.replace(/{{[^}]*}}/, d) === text)), `not from the language file: ${js(text)}`);
                });
            }
            await row('one, two and three marked apps added in English: the message names the number', async () => {
                const p = await visit({ apps: true });
                for (const n of [1, 2, 3]) {
                    fresh();
                    await p.addAll(...[['p.bank'], ['p.two'], ['p.three']].slice(0, n));
                    const text = p.toasts[p.toasts.length - 1] ?? '';
                    need(times(text, 'en', n) === 1 && /\bapps?\b/i.test(text) && !/[{}_]/.test(text), `${n} added: ${js(p.toasts)}`);
                }
            });
            await row('several apps added while the file of the language cannot be read: the message is in English and names the number', async () => {
                for (const how of ['missing', 'error', 'cut']) {
                    const text = await addThree(await visit({ apps: true, files: (u) => (u.includes('de.json') ? how : 0) }, { nm_locale: 'de' }));
                    need(times(text, 'en', 3) === 1 && /\bapps\b/i.test(text) && !/[{}_]/.test(text), `${how}: ${js(text)}`);
                }
            });
            await row('a text with a value in it has the same value in every language', async () => {
                const values = (t) => [...String(t).matchAll(/{{\s*(.*?)\s*}}/g)].map((m) => m[1]).sort().join(' ');
                const wrong = Object.entries(texts).flatMap(([l, t]) => Object.keys(t).filter((k) => k in en && values(t[k]) !== values(en[k])).map((k) => `${l} ${k}`));
                need(!wrong.length, `other values than in English: ${wrong.join(', ')}`);
            });

            // --- the colour dialog
            const field = (p) => low(p.$('#adv-hex-input').value), own = (p) => low(p.$('html').style['--nm-custom-color']);
            const kept = (p) => [low(p.store.nm_custom_color), low(inFile()?.color), low(p.$('#custom-color-indicator').style.backgroundColor), own(p)];
            const four = (c) => [c, c, c, c], WHERE = 'colour in the storage, in the file, beside the setting and of the page';
            for (const [name, code] of [['a blue', '3a7bd5'], ['a dark blue', '123456'], ['almost black', '010101'], ['almost white', 'fefefe']]) await row(`colour code typed (${name}), dialog opened again and confirmed: the code stays as it is`, async (want) => {
                fresh();
                const p = await settings({ ...OWN });
                await dialog(p); p.hex(code); await done(p);
                want(kept(p), four(`#${code}`), `after typing, ${WHERE}`);
                for (let i = 0; i < 2; i++) {
                    await dialog(p);
                    want(field(p), code, 'code in the dialog');
                    await done(p);
                    want(kept(p), four(`#${code}`), `after confirming, ${WHERE}`);
                }
            });
            const OLDER = { nm_material: 'false', nm_custom_color: '#3A7BD5' };
            const older = async () => { fresh(); fs.writeFileSync(THEME, js({ theme: 'light', material: false, color: '#3A7BD5' })); return settings({ ...OLDER }); };
            await row('colour stored by an older version, dialog opened and confirmed: it stays as it is, also at the next opening', async (want) => {
                const p = await older();
                await dialog(p); await done(p);
                want(kept(p), four('#3a7bd5'), WHERE);
                want(own(await visit({}, p.store)), '#3a7bd5', 'own colour at the next opening');
            });
            await row('preset colour picked, dialog opened and confirmed: it stays as it is', async (want) => {
                fresh();
                const p = await settings({ ...OWN });
                await changes['preset colour'][0](p); await p.idle();
                p.press('#btn-adv-color-open'); await p.idle(); await done(p);
                want(kept(p), four('#ba1a1a'), WHERE);
            });
            await row('colour dialog opened: it shows the saved colour, and the page keeps its look', async (want) => {
                const p = await older(), before = last(p);
                await dialog(p);
                want([own(p), field(p), low(p.$('#adv-color-preview').style.backgroundColor), last(p)], ['#3a7bd5', '3a7bd5', '#3a7bd5', before], 'own colour, code, preview and colour of the page');
            });
            await row('black, white, gray and red, dialog opened again and confirmed: they stay as they are', async (want) => {
                fresh();
                const p = await settings({ ...OWN });
                for (const code of ['000000', 'ffffff', '808080', 'ff0000']) {
                    await dialog(p); p.hex(code); await done(p);
                    await dialog(p); want(field(p), code, 'code in the dialog'); await done(p);
                    want(kept(p), four(`#${code}`), WHERE);
                }
            });
            await row('codes of every length: three and six digits are taken, any other leaves the colour as it was', async (want) => {
                fresh();
                const p = await settings({ ...OWN });
                for (const [text, colour] of [['', 'ff0000'], ['3A', 'ff0000'], ['F80', 'ff8800'], ['3A7B', 'ff0000'], ['3A7BD', 'ff0000'], ['3A7BD5', '3a7bd5'], ['#3a7bd5', '3a7bd5'], ['3A7BD51', 'ff0000'], ['xyz', 'ff0000']]) {
                    await dialog(p); p.hex('FF0000'); await done(p);
                    await dialog(p); p.hex(text);
                    want([field(p), own(p)], [colour, `#${colour}`], `code shown and colour of the page after "${text}"`);
                    await done(p);
                    want(kept(p), four(`#${colour}`), `"${text}" confirmed, ${WHERE}`);
                }
            });
            const slide = (id, v) => (p) => { p.$(id).value = v; p.$(id).fire('input'); };
            for (const [name, act] of [['nothing done', () => {}], ['a code typed', (p) => p.hex('00FF00')], ['a slider moved', slide('#adv-slider-h', 120)]])
                for (const [way, leave] of [['Cancel', (p) => p.press('#btn-adv-color-cancel')], ['the back key', (p) => p.back()]]) await row(`colour dialog left with ${way}, ${name}: the colour from before is back, nothing is saved`, async (want) => {
                    const p = await older(), before = last(p), file = fs.readFileSync(THEME, 'utf8');
                    await dialog(p); act(p); leave(p); await p.idle();
                    want([own(p), last(p), low(p.store.nm_custom_color), fs.readFileSync(THEME, 'utf8'), p.toasts], ['#3a7bd5', before, '#3a7bd5', file, []], 'own colour, colour of the page, storage, file and messages');
                    want(p.$('#dialog-adv-color').classList.contains('show'), false, 'dialog open');
                });
            await row('code typed, then a slider moved away and back: the colour follows the slider and stays as dark as the typed one', async (want) => {
                fresh();
                const p = await settings({ ...OWN });
                await dialog(p); p.hex('800000');
                for (const [hue, at] of [[120, 1], [0, 0]]) {
                    slide('#adv-slider-h', hue)(p);
                    const got = [1, 3, 5].map((i) => parseInt(own(p).slice(i, i + 2), 16));
                    need(got.every((c, i) => Math.abs(c - (i === at ? 128 : 0)) <= 3) && field(p) === own(p).slice(1), `hue ${hue}: colour of the page ${own(p)}, code ${field(p)}`);
                }
                const shown = own(p);
                await done(p);
                want(kept(p), four(shown), WHERE);
            });
            await row('code typed and left with Cancel, dialog opened again and confirmed: the colour from before stays', async (want) => {
                fresh();
                const p = await settings({ ...OWN });
                await dialog(p); p.hex('008000'); p.press('#btn-adv-color-cancel'); await p.idle();
                p.press('#btn-adv-color-open'); await p.idle();
                want(field(p), 'ff0000', 'code in the dialog');
                await done(p);
                want(kept(p), four('#ff0000'), WHERE);
            });
            await row('sliders: they stand at the saved colour, and a moved one gives the colour that the dialog shows and Done saves', async (want) => {
                const rgb = (c) => [1, 3, 5].map((i) => parseInt(c.slice(i, i + 2), 16));
                const p = await older();
                await dialog(p);
                need(Math.abs(p.$('#adv-slider-h').value - 215) <= 1 && Math.abs(p.$('#adv-slider-s').value - 65) <= 1, `sliders at ${p.$('#adv-slider-h').value} and ${p.$('#adv-slider-s').value}`);
                slide('#adv-slider-h', 120)(p);
                const shown = `#${field(p)}`, [r, g, b] = rgb(shown);
                need(g > r + 100 && Math.abs(r - b) <= 2, `hue moved to green: ${shown}`);
                await done(p);
                want(kept(p), four(shown), WHERE);
                await dialog(p); slide('#adv-slider-s', 0)(p);
                const gray = rgb(`#${field(p)}`);
                need(Math.max(...gray) - Math.min(...gray) <= 1, `saturation moved to nothing: ${field(p)}`);
                await done(p);
                want(kept(p), four(`#${field(p)}`), WHERE);
            });
        } finally { fs.rmSync(T, { recursive: true, force: true }); }
    }

    // home: the version of a driver that names its build is shown whole, an older driver's bare one as it is
    for (const version of ['24 (1165)', '23']) {
        const shown = {}, el = { statusLabel: { classList: { toggle() {} }, set textContent(t) { shown.label = t; } } };
        const answer = ['6.6.1', 'model', '15', '35', 'v2.4.0', version, 'lkm'].join('\n|||\n');
        new Function('localStorage', 'exec', 'translate', 'requestAnimationFrame', 'getHomeElements', 'updateHomeStats', 'readModules', 'MOD_DIR', 'NM_BIN',
            'let moduleInfoCache;\n' + extract('applyHomeData') + '\n' + extract('loadHome') + '\nreturn loadHome;')(
            { getItem: () => null, setItem: (k, v) => { shown.saved = JSON.parse(v); } }, async () => ({ errno: 0, stdout: answer, stderr: '' }),
            (k, v) => (v && v.version ? v.version : k), (f) => f(), () => el, () => {}, async () => [], '/m', '/nm')();
        await new Promise((r) => setImmediate(r));
        if (shown.label !== version || !shown.saved || !shown.saved.active) fail(`home, driver version ${version}: ${JSON.stringify(shown)}`);
    }
    process.exit(failures ? 1 : 0);
})().catch((e) => { console.log('FAIL ' + e.stack); process.exit(1); });
