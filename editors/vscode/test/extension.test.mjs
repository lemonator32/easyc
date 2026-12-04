// Tests for the VS Code extension, without VS Code:
//   node editors/vscode/test/extension.test.mjs <path to easyc>
// - the grammar, run by a small TextMate tokenizer (the subset the grammar
//   uses: match, begin/end, include, captures with patterns), on sample code
// - its list of built-in functions against the checker's and stdlib's tables
// - the extension's helpers with a stub vscode module, against real easyc
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { readFileSync, readdirSync } from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const extDir = path.join(here, '..');
const root = path.join(extDir, '..', '..');
const easyc = process.argv[2] || process.env.EASYC;
if (!easyc) throw new Error('pass the path of the easyc executable');

const grammar = JSON.parse(readFileSync(path.join(extDir, 'syntaxes', 'easyc.tmLanguage.json'), 'utf8'));

// ---- a minimal TextMate tokenizer ----------------------------------------------

function compile(rule) {
    if (rule._re !== undefined) return rule;
    rule._re = rule.match ? new RegExp(rule.match, 'dg') : null;
    rule._begin = rule.begin ? new RegExp(rule.begin, 'dg') : null;
    return rule;
}

function expand(patterns, out = []) {
    for (const p of patterns || []) {
        if (p.include) {
            const r = grammar.repository[p.include.slice(1)];
            if (!r) throw new Error(`unknown include ${p.include}`);
            if (r.patterns && !r.match && !r.begin) expand(r.patterns, out);
            else out.push(compile(r));
        } else if (p.patterns && !p.match && !p.begin) {
            expand(p.patterns, out);
        } else {
            out.push(compile(p));
        }
    }
    return out;
}

// Tokenize `line` from `pos` with `patterns`, appending [text, scopes] to toks.
// `stack` holds the open begin/end rules (carried across lines).
function tokenizeLine(line, stack, toks) {
    let pos = 0;
    const emit = (from, to, scopes) => { if (to > from) toks.push([line.slice(from, to), scopes]); };
    const scopesOf = () => stack.flatMap((f) => (f.rule.name ? [f.rule.name] : []));
    const emitCaptures = (m, caps, base) => {
        // Spans not covered by a named capture keep the base scopes.
        const marks = [];
        for (const [k, c] of Object.entries(caps || {})) {
            const idx = m.indices[+k];
            if (!idx || idx[0] === idx[1]) continue;
            if (c.patterns) {
                const sub = [];
                tokenizeFragment(m[+k], expand(c.patterns), [...base, ...(c.name ? [c.name] : [])], sub);
                marks.push({ from: idx[0], to: idx[1], sub });
            } else if (c.name) {
                marks.push({ from: idx[0], to: idx[1], scope: c.name });
            }
        }
        marks.sort((a, b) => a.from - b.from || b.to - a.to);
        let at = m.index;
        for (const mk of marks) {
            if (mk.from < at) continue; // nested captures: keep the outer one
            emit(at, mk.from, base);
            if (mk.sub) toks.push(...mk.sub);
            else emit(mk.from, mk.to, [...base, mk.scope]);
            at = mk.to;
        }
        emit(at, m.index + m[0].length, base);
    };

    while (pos <= line.length) {
        const top = stack[stack.length - 1];
        const patterns = top ? expand(top.rule.patterns) : expand(grammar.patterns);
        let best = null;
        if (top) {
            const end = new RegExp(top.rule.end, 'dg');
            end.lastIndex = pos;
            const m = end.exec(line);
            if (m) best = { m, end: true };
        }
        for (const r of patterns) {
            const re = r._re || r._begin;
            re.lastIndex = pos;
            const m = re.exec(line);
            if (m && (!best || m.index < best.m.index)) best = { m, rule: r };
        }
        if (!best) {
            emit(pos, line.length, scopesOf());
            break;
        }
        const { m } = best;
        emit(pos, m.index, scopesOf());
        if (best.end) {
            const scopes = scopesOf();
            emitCaptures(m, top.rule.endCaptures || top.rule.captures, scopes);
            stack.pop();
        } else if (best.rule._re) {
            const base = [...scopesOf(), ...(best.rule.name ? [best.rule.name] : [])];
            emitCaptures(m, best.rule.captures, base);
        } else {
            stack.push({ rule: best.rule });
            emitCaptures(m, best.rule.beginCaptures || best.rule.captures, scopesOf());
        }
        pos = m.index + m[0].length;
        if (m[0].length === 0) {
            if (best.end || !best.rule._re) { if (pos >= line.length) break; continue; }
            emit(pos, pos + 1, scopesOf());
            pos++;
        }
        if (pos >= line.length) break;
    }
}

function tokenizeFragment(text, patterns, base, out) {
    let pos = 0;
    while (pos < text.length) {
        let best = null;
        for (const r of patterns) {
            if (!r._re) continue;
            r._re.lastIndex = pos;
            const m = r._re.exec(text);
            if (m && m[0].length && (!best || m.index < best.m.index)) best = { m, r };
        }
        if (!best) { out.push([text.slice(pos), base]); return; }
        if (best.m.index > pos) out.push([text.slice(pos, best.m.index), base]);
        out.push([best.m[0], [...base, ...(best.r.name ? [best.r.name] : [])]]);
        pos = best.m.index + best.m[0].length;
    }
}

function tokenize(src) {
    const stack = [];
    const toks = [];
    for (const line of src.split('\n')) tokenizeLine(line, stack, toks);
    return toks;
}

// The innermost scope of each occurrence of `text`.
function scopesFor(toks, text) {
    return toks.filter(([t]) => t === text).map(([, s]) => s[s.length - 1] || '');
}

// ---- grammar ----------------------------------------------------------------------

test('every regular expression in the grammar compiles', () => {
    const walk = (o) => {
        if (!o || typeof o !== 'object') return;
        for (const k of ['match', 'begin', 'end']) if (typeof o[k] === 'string') new RegExp(o[k]);
        Object.values(o).forEach(walk);
    };
    walk(grammar);
    for (const r of JSON.stringify(grammar).matchAll(/"include":"#([^"]+)"/g))
        assert.ok(grammar.repository[r[1]], `#${r[1]} exists`);
});

test('scopes on representative code', () => {
    const toks = tokenize(`import "util";
// a comment with "quotes" and int
/* block
   comment */
export const string[..] *make_names(int n, Point *p) {
    string s = "tab\\there %d%% \\u{1F600} \\q";
    char c = '\\n';
    long big = 0xFF_FF + 0b1010 + 0o17 + 1_000 + 2.5e-3 + .5;
    for (int i = 0; i < n; i++) { array_push(names, to_string(i)); }
    if (p != NULL && p->x > 0) return helper(true);
    defer close(f);
    Point q = Point{ .x = 1 };
    return xs[0..2];
}
struct Point { int x; int y; };
typedef long Score;
int main() { return 0; }`);
    const one = (text) => {
        const s = scopesFor(toks, text);
        assert.ok(s.length, `token '${text}' exists`);
        return s[0];
    };
    assert.equal(one('import'), 'keyword.control.import.easyc');
    assert.equal(one('"util"'), 'string.quoted.double.import.easyc');
    assert.match(toks.find(([t]) => t.includes('a comment with'))[1].join(' '), /comment\.line/);
    assert.match(toks.find(([t]) => t.includes('block'))[1].join(' '), /comment\.block/);
    assert.equal(one('export'), 'keyword.control.import.easyc');
    assert.equal(one('make_names'), 'entity.name.function.easyc');
    assert.equal(one('main'), 'entity.name.function.easyc');
    assert.equal(one('string'), 'storage.type.builtin.easyc');
    assert.equal(one('\\t'), 'constant.character.escape.easyc');
    assert.equal(one('%d'), 'constant.other.placeholder.easyc');
    assert.equal(one('%%'), 'constant.other.placeholder.easyc');
    assert.equal(one('\\u{1F600}'), 'constant.character.escape.easyc');
    assert.equal(one('\\q'), 'invalid.illegal.escape.easyc');
    assert.equal(one('\\n'), 'constant.character.escape.easyc');
    assert.equal(one('0xFF_FF'), 'constant.numeric.hex.easyc');
    assert.equal(one('0b1010'), 'constant.numeric.binary.easyc');
    assert.equal(one('0o17'), 'constant.numeric.octal.easyc');
    assert.equal(one('1_000'), 'constant.numeric.decimal.easyc');
    assert.equal(one('2.5e-3'), 'constant.numeric.float.easyc');
    assert.equal(one('.5'), 'constant.numeric.float.easyc');
    assert.equal(one('for'), 'keyword.control.easyc');
    assert.equal(one('defer'), 'keyword.control.exception.easyc');
    assert.equal(one('array_push'), 'support.function.builtin.easyc');
    assert.equal(one('to_string'), 'support.function.builtin.easyc');
    assert.equal(one('helper'), 'entity.name.function.call.easyc');
    assert.equal(one('NULL'), 'constant.language.easyc');
    assert.equal(one('true'), 'constant.language.easyc');
    assert.equal(one('->'), 'keyword.operator.member.easyc');
    assert.equal(one('..'), 'keyword.operator.range.easyc');
    assert.equal(one('Score'), 'entity.name.type.easyc');
    assert.ok(scopesFor(toks, 'Point').includes('entity.name.type.easyc'));
    // A call at the start of a line is not a definition, nor is `return f(`.
    assert.notEqual(one('close'), 'entity.name.function.easyc');
    assert.ok(!scopesFor(toks, 'helper').includes('entity.name.function.easyc'));
    assert.ok(!scopesFor(toks, 'return').includes('entity.name.type.easyc'));
});

test('the grammar tokenizes every example and test program without leaving a string or comment open', () => {
    const files = [];
    const walk = (dir) => {
        for (const e of readdirSync(dir, { withFileTypes: true })) {
            const p = path.join(dir, e.name);
            if (e.isDirectory()) walk(p);
            else if (e.name.endsWith('.ec')) files.push(p);
        }
    };
    walk(path.join(root, 'tests', 'lang'));
    walk(path.join(root, 'examples'));
    walk(path.join(root, 'wasm', 'playground', 'examples'));
    assert.ok(files.length > 50);
    let checked = 0;
    for (const f of files) {
        const src = readFileSync(f, 'utf8');
        if (/unterminated|unclosed/i.test(src)) continue; // tests of lexer errors
        const toks = tokenize(src);
        assert.equal(toks.map(([t]) => t).join(''), src.split('\n').join(''), `${f}: no text lost`);
        const last = toks.filter(([t]) => t.trim()).pop();
        assert.ok(!last || !last[1].some((s) => /^(string|comment\.block)/.test(s)) || /\*\/\s*$/.test(src.trim()),
            `${f}: ends inside ${last && last[1].join(' ')}`);
        checked++;
    }
    assert.ok(checked > 50);
});

test('built-in function names match the checker and the standard library', () => {
    const check = readFileSync(path.join(root, 'src', 'sema', 'check.c'), 'utf8');
    const start = check.indexOf('} builtin_funcs[] = {');
    const table = check.slice(start, check.indexOf('};', start));
    const stdlib = readFileSync(path.join(root, 'src', 'vm', 'stdlib.c'), 'utf8');
    const expected = new Set([
        ...[...table.matchAll(/\{"([a-z_]+)"/g)].map((m) => m[1]).filter((n) => !n.startsWith('__')),
        ...[...stdlib.matchAll(/\{"([a-z_]+)",/g)].map((m) => m[1]),
    ]);
    const m = grammar.repository.builtins.match.match(/\\b\(([^)]*)\)/);
    const actual = new Set(m[1].split('|'));
    assert.deepEqual([...actual].sort(), [...expected].sort());
});

test('keywords and type names match the lexer', () => {
    const tokens = readFileSync(path.join(root, 'src', 'front', 'token.h'), 'utf8');
    const words = [...tokens.matchAll(/X\(KW_[A-Z0-9_]+, "([a-zA-Z0-9_]+)"\)/g)].map((m) => m[1]);
    assert.ok(words.length > 40);
    const r = grammar.repository;
    const src = JSON.stringify([r.keywords, r.types, r.constants]);
    const highlighted = new Set(src.replace(/\\\\b/g, ' ').match(/[A-Za-z0-9_]+/g));
    for (const w of words) assert.ok(highlighted.has(w), `'${w}' is highlighted`);
});

// ---- extension helpers --------------------------------------------------------------

const require = createRequire(import.meta.url);
const Module = require('node:module');
const realLoad = Module._load;
Module._load = function load(request, ...rest) {
    if (request === 'vscode') return { DiagnosticSeverity: { Error: 0, Warning: 1, Information: 2 } };
    return realLoad.call(this, request, ...rest);
};
const ext = require(path.join(extDir, 'extension.js'));
Module._load = realLoad;

const cfg = { executable: easyc, includePaths: ['lib', '/abs/inc'], defines: ['DEBUG', 'N=3'] };

test('checkArgs builds an easyc check command for a buffer', () => {
    assert.deepEqual(ext.checkArgs('/w/src/a.ec', cfg, '/w'),
        ['check', '--json', '--name=/w/src/a.ec', '-I', path.join('/w', 'lib'), '-I', '/abs/inc',
            '-DDEBUG', '-DN=3', '-']);
});

function runCheck(fileName, text, extra = {}) {
    const args = ext.checkArgs(fileName, { ...cfg, includePaths: [], defines: [], ...extra }, root);
    const r = spawnSync(easyc, args, { input: text, encoding: 'utf8', cwd: root });
    return { status: r.status, parsed: ext.parseCheckOutput(r.stdout, (range, message, severity) => ({ range, message, severity })) };
}

test('diagnostics for an unsaved buffer, with 0-based ranges', () => {
    const file = path.join(root, 'tests', 'cli', 'unsaved.ec');
    const { status, parsed } = runCheck(file, 'int main() {\n    int n = "x";\n    return n;\n}\n');
    assert.equal(status, 65);
    assert.equal(parsed.ok, false);
    const [d] = parsed.byFile.get(file);
    assert.deepEqual(d.range, { line: 1, col: 12, endLine: 1, endCol: 15 });
    assert.equal(d.severity, 'error');
    assert.match(d.message, /cannot convert 'string' to 'int'/);

    const ok = runCheck(file, 'int main() { return 0; }\n');
    assert.equal(ok.status, 0);
    assert.equal(ok.parsed.ok, true);
    assert.equal(ok.parsed.byFile.size, 0);
});

test('imports resolve next to the buffer, and their errors name their file', () => {
    const file = path.join(root, 'tests', 'cli', 'unsaved.ec');
    const { parsed } = runCheck(file, 'import "_inc/bad_lib";\nint main() { return 0; }\n');
    const files = [...parsed.byFile.keys()];
    assert.equal(files.length, 1);
    assert.match(files[0], /_inc\/bad_lib\.ec$/);
    assert.match(parsed.byFile.get(files[0])[0].message, /undeclared identifier 'missing_name'/);
    const good = runCheck(file, 'import "greeting";\nint main() { return 0; }\n', { includePaths: [path.join(root, 'tests', 'cli', '_inc')] });
    assert.equal(good.parsed.ok, true);
});

test('defines are passed through', () => {
    const file = path.join(root, 'tests', 'cli', 'unsaved.ec');
    const src = 'int main() { return LIMIT; }\n';
    assert.equal(runCheck(file, src).parsed.ok, false);
    assert.equal(runCheck(file, src, { defines: ['LIMIT=3'] }).parsed.ok, true);
});
