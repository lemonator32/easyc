// Tests for the playground's worker logic (wasm/playground/protocol.mjs)
// against the built package, and for its example programs.
//   node wasm/test/playground.test.mjs <build>/npm
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync, readdirSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const dir = process.env.EASYC_NPM_DIR || process.argv[2];
if (!dir) throw new Error('pass the npm package directory (or set EASYC_NPM_DIR)');
const { EasyC } = await import(pathToFileURL(path.join(dir, 'easyc.mjs')).href);
const here = path.dirname(fileURLToPath(import.meta.url));
const playgroundDir = path.join(here, '..', 'playground');
const { createHandler, PROGRAM_NAME } = await import(
    pathToFileURL(path.join(playgroundDir, 'protocol.mjs')).href);
const { tokenize } = await import(pathToFileURL(path.join(playgroundDir, 'highlight.mjs')).href);

function harness() {
    const messages = [];
    const waiters = [];
    const post = (m) => {
        messages.push(m);
        for (const w of [...waiters]) {
            if (w.pred(m)) {
                waiters.splice(waiters.indexOf(w), 1);
                w.resolve(m);
            }
        }
    };
    const h = createHandler(EasyC, post);
    const waitFor = (pred) => {
        const found = messages.find(pred);
        if (found) return Promise.resolve(found);
        return new Promise((resolve) => waiters.push({ pred, resolve }));
    };
    const output = (id) => messages.filter((m) => m.type === 'out' && m.id === id).map((m) => m.text).join('');
    const final = (id) => waitFor((m) => m.id === id && ['done', 'failed', 'result', 'incomplete'].includes(m.type));
    return { h, messages, waitFor, output, final };
}

test('posts ready with the version', async () => {
    const { h, waitFor } = harness();
    await h.start();
    const m = await waitFor((x) => x.type === 'ready');
    assert.match(m.version, /^\d+\.\d+\.\d+/);
});

test('runs a program: output, exit code and time', async () => {
    const { h, final, output } = harness();
    h.handle({ type: 'run', id: 1, src: 'int main() { print("hi %d", 6 * 7); return 4; }' });
    const m = await final(1);
    assert.equal(m.type, 'done');
    assert.equal(m.exitCode, 4);
    assert.ok(m.ms >= 0);
    assert.equal(output(1), 'hi 42\n');
});

test('compile errors carry diagnostics for the editor', async () => {
    const { h, final } = harness();
    h.handle({ type: 'run', id: 1, src: 'int main() {\n    return "x";\n}' });
    const m = await final(1);
    assert.equal(m.type, 'failed');
    assert.equal(m.error.status, 'load');
    const d = m.error.diagnostics[0];
    assert.deepEqual([d.file, d.line, d.col], [PROGRAM_NAME, 2, 12]);
    assert.match(d.text, /main\.ec:2:12: error: cannot convert/);
});

test('uncaught runtime errors are reported once, with a trace', async () => {
    const { h, final, output } = harness();
    h.handle({ type: 'run', id: 1, src: 'int f(int d) { return 1 / d; }\nint main() { print("before"); return f(0); }' });
    const m = await final(1);
    assert.equal(m.type, 'failed');
    assert.equal(m.error.status, 'runtime');
    assert.match(m.error.message, /division by zero/);
    assert.match(m.error.trace, /at f .*\n.*at main/);
    assert.equal(output(1), 'before\n'); // the trace is not printed as output too
});

test('stop interrupts a running program; one program runs at a time', async () => {
    const { h, final } = harness();
    const done = h.handle({ type: 'run', id: 1, src: 'int main() { while (true) {} return 0; }' });
    await new Promise((r) => setTimeout(r, 30));
    h.handle({ type: 'run', id: 2, src: 'int main() { return 0; }' });
    const busy = await final(2);
    assert.equal(busy.type, 'failed');
    assert.equal(busy.error.status, 'busy');
    const t0 = Date.now();
    h.handle({ type: 'stop' });
    await done;
    const m = await final(1);
    assert.equal(m.type, 'failed');
    assert.equal(m.stopped, true);
    assert.ok(Date.now() - t0 < 1000, 'stopped promptly');
    h.handle({ type: 'run', id: 3, src: 'int main() { return 0; }' });
    assert.equal((await final(3)).type, 'done');
});

test('REPL: declarations, values, multi-line input and commands', async () => {
    const { h, final, output } = harness();
    const ev = async (id, line) => { h.handle({ type: 'eval', id, line }); return final(id); };
    assert.equal((await ev(1, 'int sq(int x) { return x * x; }')).value, undefined);
    assert.deepEqual(await ev(2, 'sq(12)').then((m) => [m.type, m.value, m.valueType]), ['result', '144', 'int']);
    assert.equal((await ev(3, 'int add(int a,')).type, 'incomplete');
    assert.equal((await ev(4, '        int b) { return a + b; }')).type, 'result');
    assert.equal((await ev(5, 'add(2, 3)')).value, '5');
    assert.equal((await ev(6, ':type sq(2) > 3')).text, 'bool');
    assert.match((await ev(7, ':help')).text, /:reset/);
    assert.match((await ev(8, ':disasm sq')).text, /^function sq/);
    const unknown = await ev(9, ':nope');
    assert.equal(unknown.type, 'failed');
    assert.match(unknown.error.message, /unknown command ':nope'/);
    await ev(10, 'print("from the repl");');
    assert.equal(output(10), 'from the repl\n');
    const bad = await ev(11, 'missing_name');
    assert.equal(bad.type, 'failed');
    assert.equal(bad.error.diagnostics[0].line, 1);
    assert.match((await ev(12, ':reset')).text, /forgotten/);
    assert.equal((await ev(13, 'sq(2)')).type, 'failed');
});

test('REPL: stop interrupts a running input, and only that one', async () => {
    const { h, final } = harness();
    h.handle({ type: 'eval', id: 1, line: 'int n = 0;' });
    await final(1);
    h.handle({ type: 'stop' }); // while idle: must not affect the next input
    h.handle({ type: 'eval', id: 2, line: 'n + 1' });
    assert.equal((await final(2)).value, '1');
    h.handle({ type: 'eval', id: 3, line: 'while (true) { n++; }' });
    await new Promise((r) => setTimeout(r, 30));
    h.handle({ type: 'stop' });
    const m = await final(3);
    assert.equal(m.type, 'failed');
    assert.equal(m.stopped, true);
    h.handle({ type: 'eval', id: 4, line: 'n > 0' });
    assert.equal((await final(4)).value, 'true');
});

test('the example programs behave as their comments say', async () => {
    const examplesDir = path.join(playgroundDir, 'examples');
    const names = readdirSync(examplesDir).filter((f) => f.endsWith('.ec')).sort();
    assert.deepEqual(names, ['busy.ec', 'errors.ec', 'hello.ec', 'structs.ec']);
    const html = readFileSync(path.join(playgroundDir, 'index.html'), 'utf8');
    for (const n of names) assert.ok(html.includes(`value="${n.slice(0, -3)}"`), `${n} is in the menu`);

    const { h, final, output } = harness();
    const run = async (id, name) => {
        h.handle({ type: 'run', id, src: readFileSync(path.join(examplesDir, name), 'utf8') });
        return final(id);
    };
    assert.equal((await run(1, 'hello.ec')).exitCode, 0);
    assert.match(output(1), /^Hello, EasyC!\n1 squared is 1\n/);
    assert.equal((await run(2, 'structs.ec')).exitCode, 0);
    assert.match(output(2), /ada +142\ngrace +250\ntotal +392\n/);
    const errors = await run(3, 'errors.ec');
    assert.equal(errors.type, 'failed');
    assert.match(errors.error.message, /index 3 is out of range/);
    assert.match(output(3), /rejected \(code 2\).*\n.*rejected \(code 1\).*\ncleanup runs/);

    h.handle({ type: 'run', id: 4, src: readFileSync(path.join(examplesDir, 'busy.ec'), 'utf8') });
    await new Promise((r) => setTimeout(r, 200));
    h.handle({ type: 'stop' });
    const busy = await final(4);
    assert.equal(busy.stopped, true);
});

test('every element the page script uses exists in index.html', () => {
    const js = readFileSync(path.join(playgroundDir, 'playground.mjs'), 'utf8');
    const html = readFileSync(path.join(playgroundDir, 'index.html'), 'utf8');
    const ids = [...js.matchAll(/\$\('([^']+)'\)/g)].map((m) => m[1]);
    assert.ok(ids.length >= 10);
    for (const id of new Set(ids)) assert.ok(html.includes(`id="${id}"`), `#${id} exists`);
    // Program output is inserted as text, never as HTML.
    assert.ok(!/innerHTML|insertAdjacentHTML|outerHTML/.test(js));
});

// [cls, text] pairs, without the unhighlighted ones.
const marked = (src) => tokenize(src).filter((t) => t.cls).map((t) => [t.cls, t.text]);

test('highlighting: tokens cover the text exactly', () => {
    const examplesDir = path.join(playgroundDir, 'examples');
    const sources = readdirSync(examplesDir).map((f) => readFileSync(path.join(examplesDir, f), 'utf8'));
    sources.push('', '"unterminated\nint x;', '/* open', "'\\", 'x = "a\\');
    for (const src of sources) assert.equal(tokenize(src).map((t) => t.text).join(''), src);
});

test('highlighting: keywords, types, literals and calls', () => {
    assert.deepEqual(marked('struct Player { int hp; };'),
        [['kw', 'struct'], ['type', 'Player'], ['type', 'int']]);
    assert.deepEqual(marked('if (p != NULL) return f(1.5e3, 0x1F, .5);'), [
        ['kw', 'if'], ['op', '!='], ['const', 'NULL'], ['kw', 'return'], ['call', 'f'],
        ['num', '1.5e3'], ['num', '0x1F'], ['num', '.5'],
    ]);
    assert.deepEqual(marked('print ("%5.2f\\n", s->x);'), [
        ['fn', 'print'], ['str', '"'], ['fmt', '%5.2f'], ['esc', '\\n'], ['str', '"'], ['op', '->'],
    ]);
    // A range is not a float.
    assert.deepEqual(marked('a[1..2]'), [['num', '1'], ['op', '..'], ['num', '2']]);
    // Keywords inside comments and strings are not keywords; comments do not nest.
    assert.deepEqual(marked('/* int /* if */ x // return\n"for"'),
        [['com', '/* int /* if */'], ['com', '// return'], ['str', '"for"']]);
    // Unterminated literals and comments, and bad escapes, are marked as errors.
    assert.deepEqual(marked('"abc\nx'), [['bad', '"abc']]);
    assert.deepEqual(marked('/* never closed'), [['bad', '/* never closed']]);
    assert.deepEqual(marked("'\\q'"), [['str', "'"], ['bad', '\\q'], ['str', "'"]]);
});
