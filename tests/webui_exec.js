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
const SAFE = /^(shellQuote|shellNum)\((?:[^()]|\([^()]*\))*\)$|^\w+\.map\(shellNum\)\.join\(' '\)$|^ruleAddCmd\(r\)$/;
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
const cmds = [];
const code = [pick(/const shellQuote = .*\n/), pick(/const shellNum = .*\n/), pick(/const uidKey = .*\n/), pick(/const canonicalUid = .*\n/),
    extract('withExclusionList') || '', extract('addExclusion'), extract('removeExclusion')].join('\n');
const run = new Function('exec', 'readExclusionsJson', 'writeExclusionsJson', 'showToast', 'translate', 'loadExclusions',
    'renderEmptyState', 'document', 'NM_BIN', code + '\nreturn { addExclusion, removeExclusion,' +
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
        const writers = new Function('exec', 'activeTheme', 'isMaterial', 'customColor', 'useExpressivePalette', '_nmSeed', 'nmThemeDirty',
            [pick(/const NM_DATA = .*\n/), pick(/const FILES = .*\n/), pick(/const shellQuote = .*\n/),
             extract('writeExclusionsJson'), extract('syncThemeToDisk'), 'return { writeExclusionsJson, syncThemeToDisk };'].join('\n'));
        const written = [];
        const w = writers(async (c) => { written.push(c); return { errno: 0 }; }, 'dark', true, '#000000', true, null, false);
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
    // writeExclusionsJson() statement uses its result (allowed: a .then() chain, a Promise.all() member, and
    // syncThemeToDisk, whose values localStorage keeps as well)
    const lines = src.split('\n'), theme = extract('syncThemeToDisk') || '';
    lines.forEach((line, n) => {
        if (!/(^|[{;]|=>)\s*(await\s+)?(exec|writeExclusionsJson)\(/.test(line)) return;
        if (line.includes('.then(') || (n && lines[n - 1].includes('Promise.all(')) || theme.includes(line)) return;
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
        new Function('document', 'window', 'exec', 'shellQuote', 'MOD_DIR', 'showToast', 'loadModule', 'unloadModule', 'attachPullToRefresh', 'openAppSelector',
            extract('initDelegationAndAttach') + '\nreturn initDelegationAndAttach;')(
            doc, {}, async (c) => { const k = c.split(' ')[0]; steps.push(k); return { errno: failOn.includes(k) ? 1 : 0, stdout: '', stderr: k }; },
            (v) => `'${v}'`, '/m', (t) => toastsMod.push(t),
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
        const far = new Function('renderFilteredApps', 'let filterTimeout;\n' + (src.match(/^let filterResolve.*\n/m) || [''])[0] +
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
            'let exclusionsLoadId = 0;\n' + pick(/const uidKey = .*\n/) + extract('parseExclusionsJson') + '\n' + extract('loadExclusions') +
            '\nreturn loadExclusions;')(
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
        const hot = (rules) => {
            const nm = { rules, failOn: null };
            const names = ['shellQuote', 'ruleUidArgs', 'ruleAddCmd', 'ruleDelCmd', 'getExternalRules', 'unloadExternalModule', 'loadExternalModule'];
            const fns = new Function('exec', 'NM_BIN', 'MOD_DIR', 'FILES', [pick(/const shellQuote = .*\n/), pick(/const externalSnapshots = .*\n/),
                ...names.slice(1).map((n) => extract(n)), `return { ${names.join(', ')} };`].join('\n'))(async (c) => {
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
        } finally { fs.rmSync(root, { recursive: true, force: true }); }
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
    process.exit(failures ? 1 : 0);
})().catch((e) => { console.log('FAIL ' + e.stack); process.exit(1); });
