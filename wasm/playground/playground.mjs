// playground.mjs - the page: an editor, program output and a REPL. EasyC
// itself runs in worker.mjs; see protocol.mjs for the messages.

import { tokenize } from './highlight.mjs';

const $ = (id) => document.getElementById(id);
const source = $('source');
const gutter = $('gutter');
const highlighted = $('highlight');
const output = $('output');
const status = $('status');
const runButton = $('run');
const stopButton = $('stop');
const examples = $('examples');
const replLog = $('repl-log');
const replInput = $('repl-input');
const replPrompt = $('repl-prompt');

const STORAGE_KEY = 'easyc-playground-source';
const STOP_GRACE_MS = 1500; // then the worker is replaced

let worker = null;
let ready = false;
let nextId = 1;
let runId = 0;        // id of the running program, 0 if none
let replBusyId = 0;   // id of the REPL line being evaluated, 0 if none
let stopTimer = 0;
const replHistory = [];
let historyPos = 0;

// ---- output ----------------------------------------------------------------

function append(parent, text, cls) {
    const span = document.createElement('span');
    if (cls) span.className = cls;
    span.textContent = text;
    parent.append(span);
    parent.scrollTop = parent.scrollHeight;
    return span;
}

function appendError(parent, error, stopped) {
    if (stopped) {
        append(parent, 'stopped\n', 'note');
        return;
    }
    const diags = (error.diagnostics || []).filter((d) => d.severity === 'error' || d.severity === 'warning');
    if (diags.length) {
        for (const d of diags) {
            // Diagnostics in the program link to its line.
            if (d.file === 'main.ec' && d.line) {
                const a = document.createElement('a');
                a.className = 'diag';
                a.href = '#';
                a.textContent = d.text.endsWith('\n') ? d.text : `${d.text}\n`;
                a.title = 'Show in the editor';
                a.addEventListener('click', (e) => {
                    e.preventDefault();
                    selectRange(d.line, d.col, d.endLine || d.line, d.endCol || d.col + 1);
                });
                parent.append(a);
            } else {
                append(parent, d.text.endsWith('\n') ? d.text : `${d.text}\n`, 'err');
            }
        }
    } else {
        append(parent, `error: ${error.message}\n`, 'err');
        if (error.trace) append(parent, `${error.trace.replace(/\n?$/, '\n')}`, 'err');
    }
    parent.scrollTop = parent.scrollHeight;
}

// ---- editor ----------------------------------------------------------------

// Redraw the line numbers and the highlighted copy of the text.
function refresh() {
    const text = source.value;
    const lines = text.split('\n').length;
    let numbers = '';
    for (let i = 1; i <= lines; i++) numbers += `${i}\n`;
    gutter.textContent = numbers;
    const nodes = tokenize(text).map((t) => {
        if (!t.cls) return t.text;
        const span = document.createElement('span');
        span.className = `tok-${t.cls}`;
        span.textContent = t.text;
        return span;
    });
    // A <pre> does not show an empty last line; the textarea does.
    if (text.endsWith('\n') || text === '') nodes.push(' ');
    highlighted.replaceChildren(...nodes);
    syncScroll();
}

// The highlighted copy stays out of the way of the textarea's scrollbars, so
// that both can scroll exactly as far.
function syncScroll() {
    highlighted.style.right = `${source.offsetWidth - source.clientWidth}px`;
    highlighted.style.bottom = `${source.offsetHeight - source.clientHeight}px`;
    highlighted.scrollTop = source.scrollTop;
    highlighted.scrollLeft = source.scrollLeft;
    gutter.scrollTop = source.scrollTop;
}

// Offset in source.value of (line, col), both 1-based; col counts code points.
function offsetOf(line, col) {
    const text = source.value;
    let off = 0;
    for (let l = 1; l < line && off >= 0; l++) {
        off = text.indexOf('\n', off);
        if (off < 0) return text.length;
        off++;
    }
    for (let c = 1; c < col && off < text.length && text[off] !== '\n'; c++) {
        off += text.codePointAt(off) > 0xffff ? 2 : 1;
    }
    return off;
}

function selectRange(line, col, endLine, endCol) {
    const start = offsetOf(line, col);
    const end = Math.max(start + 1, offsetOf(endLine, endCol));
    source.focus();
    source.setSelectionRange(start, end);
    const lineHeight = parseFloat(getComputedStyle(source).lineHeight) || 20;
    source.scrollTop = Math.max(0, (line - 3) * lineHeight);
    refresh();
}

function setSource(text) {
    source.value = text;
    refresh();
    save();
}

function save() {
    try { localStorage.setItem(STORAGE_KEY, source.value); } catch { /* storage may be off */ }
}

async function loadExample(name) {
    const r = await fetch(new URL(`examples/${name}.ec`, import.meta.url));
    if (!r.ok) throw new Error(`cannot load example '${name}' (${r.status})`);
    setSource(await r.text());
}

// Share links carry the program in the URL fragment as base64url UTF-8.
function encodeSource(text) {
    const bytes = new TextEncoder().encode(text);
    let bin = '';
    for (const b of bytes) bin += String.fromCharCode(b);
    return btoa(bin).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '');
}

function decodeSource(s) {
    const bin = atob(s.replace(/-/g, '+').replace(/_/g, '/'));
    return new TextDecoder().decode(Uint8Array.from(bin, (c) => c.charCodeAt(0)));
}

// ---- the worker ------------------------------------------------------------

function startWorker() {
    ready = false;
    worker = new Worker(new URL('./worker.mjs', import.meta.url), { type: 'module' });
    worker.onmessage = (e) => onMessage(e.data);
    worker.onerror = async (e) => {
        status.textContent = 'The EasyC worker failed to start';
        let message = e.message || 'the worker failed to start';
        // The usual cause: serving wasm/playground, which has the page's
        // sources but not the EasyC module the build copies next to them.
        try {
            const r = await fetch(new URL('./easyc.mjs', import.meta.url), { method: 'HEAD' });
            if (!r.ok) {
                message = 'easyc.mjs is missing next to this page. Serve the built playground '
                    + '(build/wasm-emscripten/playground), not wasm/playground';
            }
        } catch { /* keep the worker's message */ }
        append(output, `error: ${message}\n`, 'err');
    };
    updateButtons();
}

function onMessage(msg) {
    switch (msg.type) {
    case 'ready':
        ready = true;
        $('version').textContent = `EasyC ${msg.version}`;
        status.textContent = 'Ready';
        replInput.disabled = false;
        updateButtons();
        break;
    case 'fatal':
        status.textContent = 'EasyC could not be loaded';
        append(output, `error: ${msg.message}\n`, 'err');
        break;
    case 'out':
        if (msg.id === runId) append(output, msg.text);
        else if (msg.id === replBusyId) append(replLog, msg.text);
        break;
    case 'done':
        if (msg.id !== runId) break;
        append(output, `\nexited with code ${msg.exitCode}\n`, msg.exitCode === 0 ? 'ok' : 'err');
        finishRun(`Finished in ${formatMs(msg.ms)}`);
        break;
    case 'failed':
        if (msg.id === runId) {
            appendError(output, msg.error, msg.stopped);
            finishRun(msg.stopped ? 'Stopped' : msg.error.status === 'load' ? 'Did not compile' : 'Failed');
        } else if (msg.id === replBusyId) {
            appendError(replLog, msg.error, msg.stopped);
            finishRepl(false);
        }
        break;
    case 'result':
        if (msg.id !== replBusyId) break;
        if (msg.text !== undefined) append(replLog, `${msg.text}\n`, 'note');
        else if (msg.value !== undefined) append(replLog, `${msg.value} : ${msg.valueType}\n`);
        finishRepl(false);
        break;
    case 'incomplete':
        if (msg.id === replBusyId) finishRepl(true);
        break;
    default:
        break;
    }
}

function formatMs(ms) {
    return ms < 1000 ? `${Math.round(ms)} ms` : `${(ms / 1000).toFixed(2)} s`;
}

function updateButtons() {
    runButton.disabled = !ready || runId !== 0;
    stopButton.disabled = runId === 0 && replBusyId === 0;
}

function run() {
    if (!ready || runId) return;
    save();
    output.textContent = '';
    runId = nextId++;
    status.textContent = 'Running…';
    worker.postMessage({ type: 'run', id: runId, src: source.value });
    updateButtons();
}

function finishRun(text) {
    runId = 0;
    clearTimeout(stopTimer);
    status.textContent = text;
    updateButtons();
}

function finishRepl(incomplete) {
    replBusyId = 0;
    clearTimeout(stopTimer);
    replPrompt.textContent = incomplete ? '...' : '>';
    replInput.disabled = false;
    replInput.focus();
    updateButtons();
}

// Stop interrupts at the next slice; a worker that does not answer in time
// (stuck in a long native call, say) is replaced, losing the REPL's state.
function stop() {
    if (!runId && !replBusyId) return;
    status.textContent = 'Stopping…';
    worker.postMessage({ type: 'stop' });
    clearTimeout(stopTimer);
    stopTimer = setTimeout(() => {
        worker.terminate();
        if (runId) {
            append(output, 'stopped (the worker was restarted)\n', 'note');
            finishRun('Stopped');
        }
        if (replBusyId) {
            append(replLog, 'stopped (the worker was restarted; REPL declarations are lost)\n', 'note');
            finishRepl(false);
        }
        replInput.disabled = true;
        status.textContent = 'Restarting…';
        startWorker();
    }, STOP_GRACE_MS);
}

function submitRepl(line) {
    if (!ready || replBusyId) return;
    if (line.trim()) {
        replHistory.push(line);
        historyPos = replHistory.length;
    }
    append(replLog, `${replPrompt.textContent} ${line}\n`, 'echo');
    replBusyId = nextId++;
    replInput.disabled = true;
    worker.postMessage({ type: 'eval', id: replBusyId, line });
    updateButtons();
}

// ---- events ----------------------------------------------------------------

runButton.addEventListener('click', run);
stopButton.addEventListener('click', stop);

$('share').addEventListener('click', async () => {
    const url = new URL(location.href);
    url.hash = `code=${encodeSource(source.value)}`;
    window.history.replaceState(null, '', url);
    try {
        await navigator.clipboard.writeText(url.href);
        status.textContent = 'Link copied';
    } catch {
        status.textContent = 'Link in the address bar';
    }
});

examples.addEventListener('change', () => {
    loadExample(examples.value).catch((e) => append(output, `error: ${e.message}\n`, 'err'));
});

source.addEventListener('input', () => { refresh(); save(); });
source.addEventListener('scroll', syncScroll);
new ResizeObserver(syncScroll).observe(source);
source.addEventListener('keydown', (e) => {
    if (e.key === 'Enter' && (e.ctrlKey || e.metaKey)) {
        e.preventDefault();
        run();
    } else if (e.key === 'Tab' && !e.shiftKey && !e.ctrlKey && !e.metaKey && !e.altKey) {
        // Indent instead of leaving the editor (Esc then Tab still moves focus).
        e.preventDefault();
        document.execCommand('insertText', false, '    ') ||
            source.setRangeText('    ', source.selectionStart, source.selectionEnd, 'end');
        refresh();
    } else if (e.key === 'Escape') {
        source.blur();
    }
});

$('repl-form').addEventListener('submit', (e) => {
    e.preventDefault();
    const line = replInput.value;
    replInput.value = '';
    submitRepl(line);
});
replInput.addEventListener('keydown', (e) => {
    if (e.key === 'ArrowUp' && historyPos > 0) {
        e.preventDefault();
        replInput.value = replHistory[--historyPos];
    } else if (e.key === 'ArrowDown' && historyPos < replHistory.length) {
        e.preventDefault();
        historyPos++;
        replInput.value = historyPos < replHistory.length ? replHistory[historyPos] : '';
    }
});
document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape' && (runId || replBusyId)) stop();
});

// ---- start -----------------------------------------------------------------

(async () => {
    const hash = new URLSearchParams(location.hash.slice(1)).get('code');
    let initial = null;
    if (hash) {
        try { initial = decodeSource(hash); } catch { /* a broken link: fall through */ }
    }
    if (initial === null) {
        try { initial = localStorage.getItem(STORAGE_KEY); } catch { /* storage may be off */ }
    }
    if (initial !== null) setSource(initial);
    else await loadExample('hello').catch((e) => append(output, `error: ${e.message}\n`, 'err'));
})();
startWorker();
