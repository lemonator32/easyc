// protocol.mjs - what the playground's worker does, independent of the
// worker itself so it can be tested under Node.
//
// Requests (page -> worker), each with a numeric id:
//   { type: 'run', id, src }   run a program (a fresh EasyC state each time)
//   { type: 'eval', id, line } one REPL line (a session that persists)
//   { type: 'stop' }           interrupt whatever is running
// Replies (worker -> page):
//   { type: 'ready', version }
//   { type: 'out', id, text }                      print output, as it happens
//   { type: 'done', id, exitCode, ms }             a run finished
//   { type: 'result', id, value, valueType, text } a REPL line finished
//   { type: 'incomplete', id }                     the REPL line needs more lines
//   { type: 'failed', id, error, stopped, ms }     a run or line failed
// An error is { message, status, code, trace, diagnostics: [{ severity, file,
// line, col, endLine, endCol, message, text }] }.

/** Instructions per slice: between slices the worker handles 'stop'. */
export const SLICE = 200000;
export const MEMORY_LIMIT = 64 << 20;
/** The file name programs get in diagnostics. */
export const PROGRAM_NAME = 'main.ec';

const REPL_HELP = `Enter declarations, statements or an expression; an expression shows its value and type.
  :type EXPR     show the type of EXPR without evaluating it
  :disasm NAME   show the bytecode of function NAME
  :reset         forget every declaration
  :help          show this help`;

export function serializeError(e) {
    if (!e || typeof e !== 'object' || e.name !== 'EasyCError')
        return { message: String(e && e.message ? e.message : e), status: 'internal', diagnostics: [] };
    return {
        message: e.message,
        status: e.status,
        code: e.code,
        trace: e.trace,
        diagnostics: e.diagnostics.map((d) => ({
            severity: d.severity, file: d.file, line: d.line, col: d.col,
            endLine: d.endLine, endCol: d.endCol, message: d.message, text: d.text,
        })),
    };
}

/**
 * Create the request handler. post(message) sends a reply; now() returns
 * milliseconds.
 */
export function createHandler(EasyC, post, now = () => performance.now()) {
    let run = null;          // { ec, stopped } while a program runs
    let repl = null;         // { ec, session, pending, stopped }
    let replId = 0;
    let replQueue = Promise.resolve();

    const options = (stdout) => ({
        memoryLimit: MEMORY_LIMIT,
        instructionLimit: SLICE,
        limitMode: 'yield',
        stdout,
        stderr: null, // uncaught errors are reported in 'failed' replies instead
    });

    async function runProgram(id, src) {
        if (run) {
            post({ type: 'failed', id, error: { message: 'a program is already running', status: 'busy', diagnostics: [] } });
            return;
        }
        const t0 = now();
        let ec = null;
        const current = { ec: null, stopped: false };
        run = current;
        try {
            ec = await EasyC.create(options((text) => post({ type: 'out', id, text })));
            current.ec = ec;
            if (current.stopped) throw new Error('stopped');
            const m = ec.load(PROGRAM_NAME, src);
            const exitCode = await m.runMainAsync();
            post({ type: 'done', id, exitCode, ms: now() - t0 });
        } catch (e) {
            post({ type: 'failed', id, error: serializeError(e), stopped: current.stopped, ms: now() - t0 });
        } finally {
            if (ec) ec.close();
            run = null;
        }
    }

    async function replState() {
        if (!repl) {
            const ec = await EasyC.create(options((text) => post({ type: 'out', id: replId, text })));
            repl = { ec, session: ec.session(), pending: '', stopped: false, busy: false };
        }
        return repl;
    }

    async function evalLine(id, line) {
        replId = id;
        let r;
        try {
            r = await replState();
        } catch (e) {
            post({ type: 'failed', id, error: serializeError(e) });
            return;
        }
        r.stopped = false;
        const t0 = now();
        const trimmed = line.trim();
        try {
            if (!r.pending && trimmed.startsWith(':')) {
                const [cmd, ...rest] = trimmed.slice(1).split(/\s+/);
                const arg = rest.join(' ');
                let text;
                if (cmd === 'help') text = REPL_HELP;
                else if (cmd === 'reset') { r.session.reset(); text = 'all declarations forgotten'; }
                else if (cmd === 'type' && arg) text = r.session.type(arg);
                else if (cmd === 'disasm' && arg) text = r.session.disassemble(arg).replace(/\n$/, '');
                else throw new Error(`unknown command ':${cmd}' (try :help)`);
                post({ type: 'result', id, text });
                return;
            }
            const src = r.pending ? `${r.pending}\n${line}` : line;
            let res;
            r.busy = true;
            try {
                res = await r.session.evalAsync(src);
            } finally {
                r.busy = false;
            }
            if (!res.complete) {
                r.pending = src;
                post({ type: 'incomplete', id });
                return;
            }
            r.pending = '';
            post({ type: 'result', id, value: res.value, valueType: res.type, ms: now() - t0 });
        } catch (e) {
            r.pending = '';
            post({ type: 'failed', id, error: serializeError(e), stopped: r.stopped, ms: now() - t0 });
        }
    }

    function stop() {
        if (run) {
            run.stopped = true;
            if (run.ec) run.ec.interrupt();
        }
        // Only a running input: an interrupt requested while idle would stop
        // the next one.
        if (repl && repl.busy) {
            repl.stopped = true;
            repl.ec.interrupt();
        }
    }

    let readyPosted = false;
    return {
        /** Post 'ready' once the WebAssembly module has loaded. */
        async start() {
            const ec = await EasyC.create({ stdout: null, stderr: null });
            const version = ec.version;
            ec.close();
            if (!readyPosted) post({ type: 'ready', version });
            readyPosted = true;
        },
        /** Handle one request. Returns a promise that settles when it is done. */
        handle(msg) {
            switch (msg && msg.type) {
            case 'run': return runProgram(msg.id, String(msg.src));
            case 'eval':
                // REPL lines run one at a time, in order.
                replQueue = replQueue.then(() => evalLine(msg.id, String(msg.line)));
                return replQueue;
            case 'stop': stop(); return Promise.resolve();
            default: return Promise.resolve();
            }
        },
    };
}
