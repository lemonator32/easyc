// easyc.mjs - EasyC for JavaScript (browsers, workers and Node).
//
// A thin wrapper over the C API in include/easyc.h, compiled to WebAssembly
// (easyc-core.mjs + easyc-core.wasm). See README.md in this package.
//
//   import { EasyC } from 'easyc';
//   const ec = await EasyC.create({ stdout: (text) => console.log(text) });
//   const m = ec.load('main.ec', 'export int add(int a, int b) { return a + b; }');
//   m.call('add', 40, 2);   // 42

import createCore from './easyc-core.mjs';

// ec_Status
const OK = 0, ERR_LOAD = 1, ERR_RUNTIME = 2, ERR_MEMORY = 3, ERR_LIMIT = 4, ERR_ARG = 5,
    YIELD = 6, INCOMPLETE = 7;
const STATUS_NAMES = ['ok', 'load', 'runtime', 'memory', 'limit', 'arg', 'yield', 'incomplete'];

// ec_ValueType
const T_NONE = 0, T_BOOL = 1, T_INT = 2, T_DOUBLE = 3, T_STRING = 4, T_BYTES = 9;
const TYPE_NAMES = ['none', 'bool', 'int', 'double', 'string', 'struct', 'pointer', 'handle',
    'function', 'Bytes'];

const SEVERITIES = ['error', 'warning', 'note'];

let corePromise = null;

function loadCore(moduleArg) {
    if (!corePromise) {
        corePromise = createCore(moduleArg || {}).then((core) => {
            core.ecHosts = [];
            return core;
        });
        corePromise.catch(() => { corePromise = null; });
    }
    return corePromise;
}

/** An error reported by EasyC: diagnostics from loading, or an error a script did not catch. */
export class EasyCError extends Error {
    constructor(message, status, details = {}) {
        super(message);
        this.name = 'EasyCError';
        /** 'load' | 'runtime' | 'memory' | 'limit' | 'arg' */
        this.status = status;
        /** Compile-time (and API) diagnostics. */
        this.diagnostics = details.diagnostics || [];
        /** For runtime errors: the error's code (-1 for errors raised by the runtime). */
        this.code = details.code;
        /** For runtime errors: "    at fn (file:line:col)" lines, innermost first. */
        this.trace = details.trace;
        this.file = details.file;
        this.line = details.line;
        this.col = details.col;
    }
}

function defaultWriter(stream) {
    if (typeof process !== 'undefined' && process.stdout && process.stderr)
        return (text) => (stream === 1 ? process.stdout : process.stderr).write(text);
    const log = stream === 1 ? console.log : console.error;
    let pending = '';
    const w = (text) => {
        pending += text;
        let nl;
        while ((nl = pending.indexOf('\n')) >= 0) {
            log(pending.slice(0, nl));
            pending = pending.slice(nl + 1);
        }
    };
    w.flush = () => {
        if (pending) log(pending);
        pending = '';
    };
    return w;
}

/** An interpreter state. States share nothing; each has its own memory and limits. */
export class EasyC {
    /**
     * Create a state. Loads the WebAssembly module the first time.
     * @param {import('./easyc.d.ts').EasyCOptions} [options]
     */
    static async create(options = {}) {
        const core = await loadCore(options.moduleArg);
        return new EasyC(core, options);
    }

    /** Use EasyC.create(). */
    constructor(core, options) {
        if (!core || !core.ecHosts) throw new TypeError('use EasyC.create()');
        this._core = core;
        this._options = options;
        this._natives = [];
        this._sources = new Map();
        this._capture = '';
        this._running = false;
        this._decoders = [null, new TextDecoder(), new TextDecoder(), new TextDecoder()];
        this._out = options.stdout === null ? null : options.stdout || defaultWriter(1);
        this._err = options.stderr === null ? null : options.stderr || defaultWriter(2);

        let host = core.ecHosts.indexOf(null);
        if (host < 0) host = core.ecHosts.length;
        core.ecHosts[host] = {
            write: (stream, p, n) => this._write(stream, p, n),
            readFile: (path) => this._readFile(path),
            callNative: (id) => this._callNative(id),
        };
        this._host = host;

        let flags = 0;
        if (options.limitMode === 'yield') flags |= 1;
        else if (options.limitMode !== undefined && options.limitMode !== 'error')
            throw new TypeError(`limitMode must be 'error' or 'yield'`);
        if (options.readFile) flags |= 2;
        if (options.gcStress) flags |= 4;
        const search = (options.searchPaths || []).join('\n');
        this._scratch = core._malloc(16);
        this._S = this._withStrings([search], (sp) =>
            core._ecw_new(host, options.memoryLimit || 0, options.instructionLimit || 0, flags, sp));
        if (!this._S) {
            core._free(this._scratch);
            core.ecHosts[host] = null;
            throw new EasyCError('cannot create an EasyC state (memory limit too small?)', 'memory');
        }
    }

    /** The EasyC version, e.g. "0.1.0-dev". */
    get version() {
        return this._core.UTF8ToString(this._core._ec_version());
    }

    /** Bytes the state currently uses. */
    get memoryUsed() {
        return Number(this._core._ec_memory_used(this._S));
    }

    /** Run a full garbage collection. */
    collectGarbage() {
        this._core._ec_collect_garbage(this._live());
    }

    /**
     * Ask the running script to stop. A suspended run (limitMode 'yield') then
     * ends with an EasyCError whose status is 'limit' when it resumes.
     */
    interrupt() {
        this._core._ec_interrupt(this._live());
    }

    /**
     * Compile `src` as the module `name` (imports are resolved through readFile).
     * @returns {EasyCModule}
     */
    load(name, src) {
        const S = this._begin();
        this._sources.set(name, src);
        const st = this._withStrings([name, src], (np, _nl, sp, sl) =>
            this._core._ecw_load(S, np, sp, sl, this._scratch), true);
        if (st !== OK) throw this._error(st, src);
        return new EasyCModule(this, this._u32(this._scratch), name);
    }

    /** Read `path` with the readFile option and compile it. */
    loadFile(path) {
        const S = this._begin();
        const st = this._withStrings([path], (pp) =>
            this._core._ec_load_file(S, pp, this._scratch));
        if (st !== OK) throw this._error(st);
        return new EasyCModule(this, this._u32(this._scratch), path);
    }

    /**
     * Declare constants, enums and typedefs visible to scripts loaded later,
     * e.g. "const int MAX_PLAYERS = 4;".
     */
    declare(decls) {
        const S = this._begin();
        const st = this._withStrings([decls], (dp) => this._core._ec_declare(S, dp));
        if (st !== OK) throw this._error(st, decls);
    }

    /**
     * Make a JavaScript function callable from scripts loaded later. The
     * prototype is an EasyC declaration, e.g. "double clamp01(double v)".
     * Parameters arrive as booleans, numbers (bigint for integers outside
     * Number's safe range) and strings; the result is converted to the
     * declared return type. Throwing raises an error in the script (with the
     * exception's numeric `code`, if it has one).
     */
    registerNative(prototype, fn) {
        if (typeof fn !== 'function') throw new TypeError('registerNative needs a function');
        const S = this._begin();
        const id = this._natives.length;
        this._natives.push(fn);
        const st = this._withStrings([prototype], (pp) =>
            this._core._ecw_register_native(S, this._host, id, pp));
        if (st !== OK) {
            this._natives[id] = null;
            throw this._error(st, prototype);
        }
    }

    /** Start an interactive session (as `easyc repl` uses). */
    session() {
        return new EasyCSession(this);
    }

    /** Free the state. Modules and sessions of it cannot be used afterwards. */
    close() {
        if (!this._S) return;
        const core = this._core;
        core._ec_free(this._S);
        core._free(this._scratch);
        core.ecHosts[this._host] = null;
        this._S = 0;
        for (const w of [this._out, this._err]) if (w && w.flush) w.flush();
    }

    // ---- internals -----------------------------------------------------------

    _live() {
        if (!this._S) throw new EasyCError('this EasyC state is closed', 'arg');
        return this._S;
    }

    _begin() {
        const S = this._live();
        this._core._ec_clear_diagnostics(S);
        return S;
    }

    _u32(p) {
        return this._core.HEAPU32[p >>> 2];
    }

    _str(p) {
        return p ? this._core.UTF8ToString(p) : undefined;
    }

    // Call f with each string copied to C (NULL for null/undefined). With
    // withLengths, every pointer is followed by its string's byte length.
    _withStrings(strings, f, withLengths = false) {
        const core = this._core;
        const args = [];
        const ptrs = [];
        try {
            for (const s of strings) {
                if (s === null || s === undefined) {
                    args.push(0);
                    if (withLengths) args.push(0);
                    continue;
                }
                const text = String(s);
                const n = core.lengthBytesUTF8(text);
                const p = core._malloc(n + 1);
                if (!p) throw new EasyCError('out of memory', 'memory');
                ptrs.push(p);
                core.stringToUTF8(text, p, n + 1);
                args.push(p);
                if (withLengths) args.push(n);
            }
            return f(...args);
        } finally {
            for (const p of ptrs) core._free(p);
        }
    }

    _write(stream, p, n) {
        const text = this._decoders[stream].decode(this._core.HEAPU8.slice(p, p + n),
            { stream: true });
        if (stream === 3) this._capture += text;
        else if (stream === 1 && this._out) this._out(text);
        else if (stream === 2 && this._err) this._err(text);
    }

    _readFile(path) {
        let text;
        try {
            text = this._options.readFile(path);
        } catch {
            return null;
        }
        if (typeof text !== 'string') return null;
        this._sources.set(path, text);
        return text;
    }

    _callNative(id) {
        const core = this._core;
        const S = this._S;
        const fn = this._natives[id];
        if (!fn) return ERR_ARG;
        const n = core._ec_get_top(S);
        let result;
        try {
            const args = [];
            for (let i = 0; i < n; i++) args.push(this._toJS(i));
            result = fn(...args);
            if (result !== undefined) this._push(result);
        } catch (e) {
            const code = e && Number.isInteger(e.code) ? e.code : -1;
            const message = e instanceof Error ? e.message : String(e);
            return this._withStrings([message], (mp) => core._ecw_throw(S, code, mp));
        }
        return OK;
    }

    // Push a JavaScript value onto the value stack; throws if it cannot cross.
    _push(v) {
        const core = this._core;
        const S = this._S;
        let st;
        if (typeof v === 'boolean') st = core._ec_push_bool(S, v ? 1 : 0);
        else if (typeof v === 'bigint') st = core._ec_push_int(S, BigInt.asIntN(64, v));
        else if (typeof v === 'number') {
            st = Number.isSafeInteger(v) ? core._ec_push_int(S, BigInt(v))
                : core._ec_push_double(S, v);
        } else if (typeof v === 'string') {
            st = this._withStrings([v], (p, len) => core._ec_push_string(S, p, len), true);
        } else if (v instanceof Uint8Array) {
            // Bytes: copied into the module's memory for the call.
            const p = v.length ? core._malloc(v.length) : 0;
            if (v.length && !p) throw new EasyCError('out of memory', 'memory');
            try {
                if (p) core.HEAPU8.set(v, p);
                st = core._ec_push_bytes(S, p, v.length);
            } finally {
                if (p) core._free(p);
            }
        } else {
            throw new TypeError(`cannot pass ${v === null ? 'null' : typeof v} to EasyC ` +
                '(only booleans, numbers, bigints, strings and Uint8Arrays)');
        }
        if (st !== OK) throw this._error(st);
    }

    _toJS(index) {
        const core = this._core;
        const S = this._S;
        const t = core._ec_type_of(S, index);
        switch (t) {
        case T_NONE: return undefined;
        case T_BOOL: return core._ec_to_bool(S, index) !== 0;
        case T_INT: {
            const b = core._ec_to_int(S, index);
            return b >= BigInt(Number.MIN_SAFE_INTEGER) && b <= BigInt(Number.MAX_SAFE_INTEGER)
                ? Number(b) : b;
        }
        case T_DOUBLE: return core._ec_to_double(S, index);
        case T_STRING: {
            const p = core._ec_to_string(S, index, this._scratch + 8);
            const n = this._u32(this._scratch + 8);
            return new TextDecoder().decode(core.HEAPU8.slice(p, p + n));
        }
        case T_BYTES: {
            const p = core._ec_to_bytes(S, index, this._scratch + 8);
            const n = this._u32(this._scratch + 8);
            return core.HEAPU8.slice(p, p + n); // a copy, independent of the module's memory
        }
        default:
            if (core._ec_is_null(S, index)) return null;
            throw new TypeError(`EasyC ${TYPE_NAMES[t] || 'value'} values cannot be passed ` +
                'to JavaScript');
        }
    }

    _diagnostics(fallbackSrc) {
        const core = this._core;
        const S = this._S;
        const base = core._ecw_diagnostics(S, this._scratch + 12);
        const count = this._u32(this._scratch + 12);
        const out = [];
        for (let i = 0; i < count; i++) {
            const p = base + 28 * i;
            const h = core.HEAPU32;
            const file = this._str(h[(p + 4) >>> 2]);
            const d = {
                severity: SEVERITIES[h[p >>> 2]] || 'error',
                file,
                line: h[(p + 8) >>> 2],
                col: h[(p + 12) >>> 2],
                endLine: h[(p + 16) >>> 2],
                endCol: h[(p + 20) >>> 2],
                message: this._str(h[(p + 24) >>> 2]),
            };
            let src = file !== undefined ? this._sources.get(file) : undefined;
            if (src === undefined) src = fallbackSrc;
            d.text = this._withStrings([src], (sp, sl) => {
                const tp = core._ecw_format_diagnostic(S, i, sp, sl, 0);
                const text = this._str(tp) || d.message;
                core._free(tp);
                return text;
            }, true);
            out.push(d);
        }
        return out;
    }

    _error(st, fallbackSrc) {
        const status = STATUS_NAMES[st] || String(st);
        const diagnostics = this._S ? this._diagnostics(fallbackSrc) : [];
        if (st === ERR_RUNTIME || st === ERR_MEMORY || st === ERR_LIMIT) {
            const p = this._core._ec_last_error(this._S);
            if (p) {
                const h = this._core.HEAPU32;
                const info = {
                    diagnostics,
                    code: this._core.HEAP32[(p + 8) >>> 2],
                    trace: this._str(h[(p + 12) >>> 2]),
                    file: this._str(h[(p + 16) >>> 2]),
                    line: h[(p + 20) >>> 2],
                    col: h[(p + 24) >>> 2],
                };
                const msg = this._str(h[(p + 4) >>> 2]) || status;
                const where = info.file && info.line ? `${info.file}:${info.line}:${info.col}: ` : '';
                return new EasyCError(where + msg, status, info);
            }
        }
        const errors = diagnostics.filter((d) => d.severity === 'error');
        const MAX = 10;
        let message = errors.length ? errors.slice(0, MAX).map((d) => d.text).join('\n')
            : `EasyC call failed (${status})`;
        if (errors.length > MAX) message += `\n(and ${errors.length - MAX} more errors)`;
        return new EasyCError(message, status, { diagnostics });
    }

    // Finish a run that may yield: synchronously, or giving the event loop a
    // turn between slices.
    _finishSync(st) {
        while (st === YIELD) st = this._core._ec_resume(this._S);
        return st;
    }

    async _finishAsync(st) {
        while (st === YIELD) {
            await new Promise((resolve) => setTimeout(resolve, 0));
            if (!this._S) throw new EasyCError('the EasyC state was closed while running', 'arg');
            st = this._core._ec_resume(this._S);
        }
        return st;
    }

    _guard() {
        if (this._running)
            throw new EasyCError('a run of this state is in progress (await it first)', 'arg');
    }
}

/** A loaded script. */
export class EasyCModule {
    constructor(ec, ptr, name) {
        this._ec = ec;
        this._m = ptr;
        this.name = name;
    }

    /**
     * Call the exported function `name`. Returns its result (undefined for
     * void). A run that yields (limitMode 'yield') is finished before
     * returning; use callAsync to let other work run meanwhile.
     */
    call(name, ...args) {
        this._ec._guard();
        const [st, base] = this._startCall(name, args);
        return this._endCall(this._ec._finishSync(st), base);
    }

    /** As call(), but between instruction-limit slices the event loop runs. */
    async callAsync(name, ...args) {
        const ec = this._ec;
        ec._guard();
        ec._running = true;
        try {
            const [st, base] = this._startCall(name, args);
            return this._endCall(await ec._finishAsync(st), base);
        } finally {
            ec._running = false;
        }
    }

    /**
     * Run the script's top-level code (and that of the files it imports) if
     * it has not run yet. load() runs nothing; without initModule() the code
     * runs before the first call() or runMain(). A run that yields is
     * finished before returning; use initModuleAsync to let other work run.
     */
    initModule() {
        const ec = this._ec;
        ec._guard();
        const st = ec._finishSync(ec._core._ec_init_module(ec._begin(), this._m));
        if (st !== OK) throw ec._error(st);
    }

    /** As initModule(), but between instruction-limit slices the event loop runs. */
    async initModuleAsync() {
        const ec = this._ec;
        ec._guard();
        ec._running = true;
        try {
            const st = await ec._finishAsync(ec._core._ec_init_module(ec._begin(), this._m));
            if (st !== OK) throw ec._error(st);
        } finally {
            ec._running = false;
        }
    }

    /**
     * Run the script: its top-level code, then `int main()` or
     * `int main(string args[])` if it has one. Returns main's exit code (0
     * for a script without main).
     */
    runMain(args = []) {
        this._ec._guard();
        const [st, cleanup] = this._startMain(args);
        try {
            return this._endMain(this._ec._finishSync(st), cleanup);
        } finally {
            cleanup.free();
        }
    }

    /** As runMain(), but between instruction-limit slices the event loop runs. */
    async runMainAsync(args = []) {
        const ec = this._ec;
        ec._guard();
        ec._running = true;
        const [st, cleanup] = this._startMain(args);
        try {
            return this._endMain(await ec._finishAsync(st), cleanup);
        } finally {
            cleanup.free();
            ec._running = false;
        }
    }

    /** A bytecode listing of `func` (every function if omitted). The format may change. */
    disassemble(func) {
        const ec = this._ec;
        const S = ec._begin();
        ec._capture = '';
        const st = ec._withStrings([func], (fp) =>
            ec._core._ecw_disassemble(S, this._m, ec._host, fp));
        const text = ec._capture;
        ec._capture = '';
        if (st !== OK) throw ec._error(st);
        return text;
    }

    _startCall(name, args) {
        const ec = this._ec;
        const core = ec._core;
        const S = ec._begin();
        const base = core._ec_get_top(S);
        try {
            for (const a of args) ec._push(a);
        } catch (e) {
            core._ec_pop(S, core._ec_get_top(S) - base);
            throw e;
        }
        const st = ec._withStrings([name], (np) => core._ec_call(S, this._m, np, args.length));
        return [st, base];
    }

    _endCall(st, base) {
        const ec = this._ec;
        const core = ec._core;
        if (st !== OK) throw ec._error(st);
        const top = core._ec_get_top(ec._S);
        if (top <= base) return undefined;
        try {
            return ec._toJS(-1);
        } finally {
            core._ec_pop(ec._S, top - base);
        }
    }

    _startMain(args) {
        const ec = this._ec;
        const core = ec._core;
        const S = ec._begin();
        const strs = args.map((a) => {
            const t = String(a);
            const n = core.lengthBytesUTF8(t);
            const p = core._malloc(n + 1);
            core.stringToUTF8(t, p, n + 1);
            return p;
        });
        const argv = core._malloc(4 * strs.length + 4);
        const exitCode = core._malloc(4);
        strs.forEach((p, i) => { core.HEAPU32[(argv >>> 2) + i] = p; });
        core.HEAP32[exitCode >>> 2] = 0;
        const cleanup = {
            exitCode,
            free() {
                strs.forEach((p) => core._free(p));
                core._free(argv);
                core._free(exitCode);
            },
        };
        let st = core._ec_set_args(S, strs.length, argv);
        if (st === OK) st = core._ec_run_main(S, this._m, exitCode);
        return [st, cleanup];
    }

    _endMain(st, cleanup) {
        if (st !== OK) throw this._ec._error(st);
        return this._ec._core.HEAP32[cleanup.exitCode >>> 2];
    }
}

/**
 * An interactive session: each input is declarations, statements or one
 * expression; later inputs see earlier declarations (see EMBEDDING.md, REPL
 * sessions).
 */
export class EasyCSession {
    constructor(ec) {
        const S = ec._live();
        this._ec = ec;
        this._p = ec._core._ec_session_new(S);
        if (!this._p) throw new EasyCError('out of memory', 'memory');
        this._result = ec._core._malloc(16);
    }

    /**
     * Evaluate one input. Returns { complete: false } if it needs more lines
     * (unbalanced brackets, an open string or comment, a trailing operator);
     * otherwise { complete: true, value, type }, where value and type are
     * strings for an expression ("42", "int") and undefined otherwise.
     */
    eval(src) {
        this._ec._guard();
        const st = this._start(src);
        if (st === INCOMPLETE) return { complete: false };
        return this._end(this._ec._finishSync(st), st, src);
    }

    /** As eval(), but between instruction-limit slices the event loop runs. */
    async evalAsync(src) {
        const ec = this._ec;
        ec._guard();
        const st = this._start(src);
        if (st === INCOMPLETE) return { complete: false };
        ec._running = true;
        try {
            return this._end(await ec._finishAsync(st), st, src);
        } finally {
            ec._running = false;
        }
    }

    /** The type of an expression, without evaluating it. */
    type(expr) {
        const ec = this._ec;
        const core = ec._core;
        ec._begin();
        const buf = core._malloc(512);
        try {
            const st = ec._withStrings([expr], (ep, el) =>
                core._ec_session_type(this._live(), ep, el, buf, 512), true);
            if (st !== OK) throw ec._error(st, expr);
            return core.UTF8ToString(buf);
        } finally {
            core._free(buf);
        }
    }

    /** Load a file (through readFile): its declarations become visible to later inputs. */
    load(path) {
        const ec = this._ec;
        ec._begin();
        const st = ec._withStrings([path], (pp) => ec._core._ec_session_load(this._live(), pp));
        if (st !== OK) throw ec._error(st);
    }

    /** A bytecode listing of a function declared in the session. */
    disassemble(name) {
        const ec = this._ec;
        ec._begin();
        ec._capture = '';
        const st = ec._withStrings([name], (np) =>
            ec._core._ecw_session_disassemble(this._live(), ec._host, np));
        const text = ec._capture;
        ec._capture = '';
        if (st !== OK) throw ec._error(st);
        return text;
    }

    /** Forget every declaration made so far. */
    reset() {
        this._ec._core._ec_session_reset(this._live());
    }

    close() {
        if (!this._p) return;
        if (this._ec._S) this._ec._core._ec_session_free(this._p);
        this._ec._core._free(this._result);
        this._p = 0;
    }

    _live() {
        this._ec._live();
        if (!this._p) throw new EasyCError('this session is closed', 'arg');
        return this._p;
    }

    _start(src) {
        const ec = this._ec;
        ec._begin();
        const r = this._result;
        ec._core.HEAPU32.fill(0, r >>> 2, (r >>> 2) + 4);
        return ec._withStrings([src], (sp, sl) =>
            ec._core._ec_session_eval(this._live(), sp, sl, r), true);
    }

    _end(st, first, src) {
        const ec = this._ec;
        if (st !== OK) throw ec._error(st, src);
        const h = ec._core.HEAPU32;
        const r = this._result >>> 2;
        // A run that yielded does not report its value.
        if (first !== OK || !h[r]) return { complete: true, value: undefined, type: undefined };
        const vp = h[r + 2];
        const vn = h[r + 3];
        return {
            complete: true,
            type: ec._str(h[r + 1]),
            value: new TextDecoder().decode(ec._core.HEAPU8.slice(vp, vp + vn)),
        };
    }
}

// `using ec = await EasyC.create()` where explicit resource management exists.
if (typeof Symbol.dispose === 'symbol') {
    for (const C of [EasyC, EasyCSession]) {
        C.prototype[Symbol.dispose] = function dispose() { this.close(); };
    }
}

export default EasyC;
