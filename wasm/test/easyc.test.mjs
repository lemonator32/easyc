// Tests for the JavaScript package. Run with the package directory as the
// argument (CTest does this for the wasm-emscripten build):
//   node --test wasm/test/easyc.test.mjs   (with EASYC_NPM_DIR set)
//   node wasm/test/easyc.test.mjs <build>/npm
import { test } from 'node:test';
import assert from 'node:assert/strict';
import path from 'node:path';
import { pathToFileURL } from 'node:url';

const dir = process.env.EASYC_NPM_DIR || process.argv[2];
if (!dir) throw new Error('pass the npm package directory (or set EASYC_NPM_DIR)');
const { EasyC, EasyCError } = await import(pathToFileURL(path.join(dir, 'easyc.mjs')).href);

function collect() {
    const out = [];
    const w = (t) => out.push(t);
    w.text = () => out.join('');
    return w;
}

async function create(options = {}) {
    return EasyC.create({ stdout: collect(), stderr: collect(), ...options });
}

test('calls exported functions with values of each kind', async () => {
    const ec = await create();
    const m = ec.load('values.ec', `
        export int add(int a, int b) { return a + b; }
        export double scale(double x, float k) { return x * k; }
        export bool both(bool a, bool b) { return a && b; }
        export string greet(string who) { return "hello, " + who; }
        export long big(long x) { return x * 2; }
        export void nothing() {}
    `);
    assert.equal(m.call('add', 40, 2), 42);
    assert.equal(m.call('scale', 1.5, 2), 3);
    assert.equal(m.call('both', true, false), false);
    assert.equal(m.call('greet', 'wörld ✓'), 'hello, wörld ✓');
    assert.equal(m.call('big', 2n ** 60n), 2n ** 61n);
    assert.equal(m.call('big', 21), 42);
    assert.equal(m.call('nothing'), undefined);
    ec.close();
});

test('Bytes cross as Uint8Array, distinct from strings', async () => {
    const ec = await create();
    const saved = [];
    ec.registerNative('void save_slot(int n, Bytes data)', (n, data) => { saved.push([n, data]); });
    const m = ec.load('bytes.ec', `
        struct Rec { int id; bool on; };
        export Bytes encode(int id) { return to_bytes(Rec{ .id = id, .on = true }); }
        export int decode(Bytes b) { Rec r; return from_bytes(b, &r) ? r.id : -1; }
        export int count(Bytes b) { return b.len; }
        export void save(int id) { save_slot(id, encode(id)); }
    `);
    const b = m.call('encode', 258);
    assert.ok(b instanceof Uint8Array);
    assert.deepEqual([...b], [2, 1, 0, 0, 1, 0, 0, 0]);
    assert.equal(m.call('decode', b), 258);
    assert.equal(m.call('decode', new Uint8Array([2, 1, 0, 0, 9, 0, 0, 0])), -1);
    assert.equal(m.call('count', new Uint8Array([0, 255, 0x80, 0])), 4);
    assert.equal(m.call('count', new Uint8Array(0)), 0);
    m.call('save', 7);
    assert.equal(saved.length, 1);
    assert.equal(saved[0][0], 7);
    assert.deepEqual([...saved[0][1]], [7, 0, 0, 0, 1, 0, 0, 0]);
    // A string is not Bytes, and Bytes are not a string.
    assert.throws(() => m.call('count', 'abcd'), (e) => e instanceof EasyCError && e.status === 'arg');
    ec.close();
});

test('rejects bad arguments without leaving values on the stack', async () => {
    const ec = await create();
    const m = ec.load('args.ec', 'export int id(int x) { return x; }');
    assert.throws(() => m.call('id', 'nope'), (e) => e instanceof EasyCError &&
        e.status === 'arg' && /argument 1 of 'id' must be 'int'/.test(e.message));
    assert.throws(() => m.call('id', 1, 2), /expects 1 argument but 2 were given/);
    assert.throws(() => m.call('id', {}), TypeError);
    assert.throws(() => m.call('missing'), /no function named 'missing'/);
    assert.equal(m.call('id', 7), 7);
    ec.close();
});

test('runs main with arguments and captures output', async () => {
    const stdout = collect();
    const ec = await create({ stdout });
    const m = ec.load('main.ec', `
        int main(string args[]) {
            print("%d args, first %s", args.len, args[0]);
            return 3;
        }
    `);
    assert.equal(m.runMain(['one', 'two']), 3);
    assert.equal(stdout.text(), '2 args, first one\n');
    ec.close();
});

test('runs top-level code once, at initModule or the first run', async () => {
    const stdout = collect();
    const ec = await create({ stdout });
    const m = ec.load('top.ec', `
        int count = 0;
        print("init");
        count = 41;
        export int next() { count++; return count; }
    `);
    assert.equal(stdout.text(), '');
    m.initModule();
    assert.equal(stdout.text(), 'init\n');
    await m.initModuleAsync();
    assert.equal(stdout.text(), 'init\n');
    assert.equal(m.call('next'), 42);

    const s = ec.load('script.ec', 'print("script %d", 1 + 1);');
    assert.equal(s.runMain(), 0);
    assert.match(stdout.text(), /script 2\n$/);

    const bad = ec.load('bad_top.ec', 'int xs[..];\nprint("%d", xs[1]);');
    assert.throws(() => bad.initModule(), (e) => e instanceof EasyCError && e.status === 'runtime');
    ec.close();
});

test('reports load errors as diagnostics', async () => {
    const ec = await create();
    try {
        ec.load('bad.ec', 'int main() {\n    return "x";\n}\n');
        assert.fail('expected an error');
    } catch (e) {
        assert.ok(e instanceof EasyCError);
        assert.equal(e.status, 'load');
        assert.equal(e.diagnostics.length, 1);
        const d = e.diagnostics[0];
        assert.deepEqual([d.severity, d.file, d.line, d.col], ['error', 'bad.ec', 2, 12]);
        assert.match(d.message, /cannot convert 'string' to 'int'/);
        assert.match(d.text, /bad\.ec:2:12: error: .*\n 2 \|     return "x";\n/);
    }
    ec.close();
});

test('reports uncaught runtime errors with code, position and trace', async () => {
    const stderr = collect();
    const ec = await create({ stderr });
    const m = ec.load('rt.ec', `
        int divide(int a, int b) { return a / b; }
        export int run() { return divide(1, 0); }
        export void fail() { throw error{"custom", 42}; }
    `);
    try {
        m.call('run');
        assert.fail('expected an error');
    } catch (e) {
        assert.equal(e.status, 'runtime');
        assert.equal(e.code, -1);
        assert.equal(e.file, 'rt.ec');
        assert.equal(e.line, 2);
        assert.match(e.message, /^rt\.ec:2:\d+: division by zero$/);
        assert.match(e.trace, /at divide .*\n.*at run/);
    }
    assert.throws(() => m.call('fail'), (e) => e.code === 42 && /custom/.test(e.message));
    // The state stays usable.
    assert.throws(() => m.call('run'), /division by zero/);
    ec.close();
});

test('natives: arguments, results, errors and calls back into scripts', async () => {
    const ec = await create();
    const seen = [];
    ec.registerNative('double hypot2(double a, double b)', (a, b) => Math.hypot(a, b));
    ec.registerNative('string upper(string s)', (s) => s.toUpperCase());
    ec.registerNative('void note(string s, int n, bool b)', (s, n, b) => { seen.push([s, n, b]); });
    ec.registerNative('int checked(int n)', (n) => {
        if (n < 0) throw Object.assign(new Error('negative'), { code: 9 });
        return n * 10;
    });
    ec.registerNative('int bad_result()', () => 'not an int');
    let m;
    ec.registerNative('int twice_via_script(int n)', (n) => m.call('dbl', n));
    m = ec.load('natives.ec', `
        export int dbl(int n) { return n * 2; }
        export string run() {
            note("hi", 5, true);
            return upper("abc") + " " + to_string(hypot2(3, 4)) + " " + to_string(checked(4));
        }
        export string catch_it() {
            try { checked(-1); } catch (error e) { return e.message + " " + to_string(e.code); }
            return "no error";
        }
        export int nested() { return twice_via_script(21); }
        export int bad() { return bad_result(); }
    `);
    assert.equal(m.call('run'), 'ABC 5.0 40');
    assert.deepEqual(seen, [['hi', 5, true]]);
    assert.equal(m.call('catch_it'), 'negative 9');
    assert.throws(() => m.call('checked', -1), /no function named|not exported/);
    assert.equal(m.call('nested'), 42);
    assert.throws(() => m.call('bad'), (e) => e.status === 'runtime' || e.status === 'arg');
    assert.throws(() => ec.registerNative('int broken(', () => 0), EasyCError);
    ec.close();
});

test('declarations from JavaScript', async () => {
    const ec = await create();
    ec.declare('const int PLAYERS = 4;\nenum Mode { EASY, HARD };');
    const m = ec.load('decl.ec', 'export int f() { return PLAYERS * 10 + (int)HARD; }');
    assert.equal(m.call('f'), 41);
    assert.throws(() => ec.declare('const int = ;'), EasyCError);
    ec.close();
});

test('imports and loadFile go through readFile and searchPaths', async () => {
    const files = {
        'app/main.ec': 'import "util";\nimport "shared";\nexport int f() { return twice(lib_value()); }',
        'app/util.ec': 'export int twice(int x) { return 2 * x; }',
        'lib/shared.ec': 'export int lib_value() { return 21; }',
        'app/broken.ec': 'import "util";\nexport int g() { return missing; }',
    };
    const requested = [];
    const ec = await create({
        readFile: (p) => { requested.push(p); return files[p]; },
        searchPaths: ['lib'],
    });
    const m = ec.loadFile('app/main.ec');
    assert.equal(m.call('f'), 42);
    assert.ok(requested.includes('app/util.ec') && requested.includes('lib/shared.ec'));
    try {
        ec.loadFile('app/broken.ec');
        assert.fail('expected an error');
    } catch (e) {
        assert.equal(e.diagnostics[0].file, 'app/broken.ec');
        assert.match(e.diagnostics[0].text, /\n 2 \| export int g\(\) \{ return missing; \}/);
    }
    assert.throws(() => ec.loadFile('nope.ec'), (e) => e.status === 'load');
    ec.close();

    const noFiles = await create();
    assert.throws(() => noFiles.load('x.ec', 'import "y";'), /y/);
    noFiles.close();
});

test('memory and instruction limits', async () => {
    const ec = await create({ memoryLimit: 1 << 20, instructionLimit: 10000 });
    const m = ec.load('limits.ec', `
        export void spin() { while (true) {} }
        export int grow() { int xs[..]; while (true) { array_push(xs, 1); } return 0; }
    `);
    assert.throws(() => m.call('spin'), (e) => e.status === 'limit');
    const big = await create({ memoryLimit: 1 << 20 });
    const g = big.load('limits.ec', 'export int grow() { int xs[..]; while (true) { array_push(xs, 1); } return 0; }');
    assert.throws(() => g.call('grow'), (e) => e.status === 'memory');
    assert.ok(big.memoryUsed <= 1 << 20);
    big.close();
    ec.close();
});

test('yield mode: async runs let the event loop run, interrupt stops them', async () => {
    const ec = await create({ instructionLimit: 2000, limitMode: 'yield' });
    const m = ec.load('yield.ec', `
        export long count(long n) { long s = 0; for (long i = 0; i < n; i++) { s += i; } return s; }
        export void spin() { while (true) {} }
    `);
    // Synchronous calls finish the run.
    assert.equal(m.call('count', 10000), 49995000);

    let ticks = 0;
    const timer = setInterval(() => { ticks++; }, 0);
    const result = await m.callAsync('count', 200000);
    clearInterval(timer);
    assert.equal(result, 19999900000);
    assert.ok(ticks > 0, 'the event loop ran during the call');

    const p = m.callAsync('spin');
    assert.throws(() => m.call('count', 1), /in progress/);
    setTimeout(() => ec.interrupt(), 20);
    await assert.rejects(p, (e) => e.status === 'limit');
    assert.equal(m.call('count', 4), 6);
    ec.close();
});

test('sessions evaluate inputs like the REPL', async () => {
    const stdout = collect();
    const ec = await create({ stdout, readFile: (p) => (p === 'lib.ec' ? 'int sq(int x) { return x * x; }' : null) });
    const s = ec.session();
    assert.deepEqual(s.eval('struct Point { int x; int y; };'), { complete: true, value: undefined, type: undefined });
    assert.deepEqual(s.eval('Point p = { .x = 1, .y = 2 };'), { complete: true, value: undefined, type: undefined });
    assert.deepEqual(s.eval('p'), { complete: true, value: 'Point{ .x = 1, .y = 2 }', type: 'Point' });
    assert.deepEqual(s.eval('int f(int v) {'), { complete: false });
    assert.deepEqual(s.eval('int f(int v) {\n  return v + 1;\n}'), { complete: true, value: undefined, type: undefined });
    assert.equal(s.eval('f(41)').value, '42');
    assert.equal(s.eval('"text"').value, '"text"');
    s.eval('print("printed %d", f(8));');
    assert.equal(stdout.text(), 'printed 9\n');
    assert.equal(s.type('p.x > 0'), 'bool');
    assert.throws(() => s.eval('undefined_name'), (e) => e.status === 'load' &&
        e.diagnostics[0].line === 1 && /undeclared identifier 'undefined_name'/.test(e.message));
    s.load('lib.ec');
    assert.equal(s.eval('sq(12)').value, '144');
    assert.match(s.disassemble('sq'), /^function sq/);
    s.reset();
    assert.throws(() => s.eval('sq(2)'), /undeclared identifier 'sq'/);
    s.close();
    ec.close();
});

test('disassembly and state lifetime', async () => {
    const ec = await create();
    const m = ec.load('d.ec', 'export int sq(int v) { return v * v; }');
    assert.match(m.disassemble('sq'), /^function sq[^\n]*\n.* MUL /);
    assert.throws(() => m.disassemble('nope'), /no function 'nope'/);
    ec.close();
    assert.throws(() => m.call('sq', 2), /closed/);
    ec.close(); // closing twice is harmless
});

test('states are independent', async () => {
    const a = await create();
    const b = await create();
    const ma = a.load('g.ec', 'int n; export int bump() { n++; return n; }');
    const mb = b.load('g.ec', 'int n; export int bump() { n++; return n; }');
    ma.call('bump');
    ma.call('bump');
    assert.equal(ma.call('bump'), 3);
    assert.equal(mb.call('bump'), 1);
    a.close();
    assert.equal(mb.call('bump'), 2);
    const c = await create(); // reuses a's host slot
    assert.equal(c.load('x.ec', 'export int one() { return 1; }').call('one'), 1);
    b.close();
    c.close();
    assert.match(c.version, /^\d+\.\d+\.\d+/);
});
