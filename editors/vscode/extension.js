// extension.js - EasyC diagnostics in VS Code.
//
// Runs `easyc check --json --name=<file> -` with the editor's text on
// standard input (so unsaved changes are checked too) and shows the result
// as problems. Highlighting comes from syntaxes/easyc.tmLanguage.json.
'use strict';

const vscode = require('vscode');
const { spawn } = require('child_process');
const path = require('path');

const SEVERITY = {
    error: vscode.DiagnosticSeverity.Error,
    warning: vscode.DiagnosticSeverity.Warning,
    note: vscode.DiagnosticSeverity.Information,
};

/** @type {vscode.DiagnosticCollection} */
let collection;
/** @type {vscode.OutputChannel} */
let log;
const timers = new Map();   // uri -> pending debounce timer
const running = new Map();  // uri -> child process
let warnedMissing = false;

function config() {
    const c = vscode.workspace.getConfiguration('easyc');
    return {
        executable: c.get('executablePath') || 'easyc',
        includePaths: c.get('includePaths') || [],
        defines: c.get('defines') || [],
        checkOn: c.get('check.on') || 'type',
        delay: c.get('check.delayMs') ?? 300,
    };
}

/** The `easyc check` arguments for a document (exported for tests). */
function checkArgs(fileName, cfg, workspaceDir) {
    const args = ['check', '--json', `--name=${fileName}`];
    for (const dir of cfg.includePaths)
        args.push('-I', path.isAbsolute(dir) || !workspaceDir ? dir : path.join(workspaceDir, dir));
    for (const d of cfg.defines) args.push(`-D${d}`);
    args.push('-');
    return args;
}

/**
 * Convert `easyc check --json` output to diagnostics, grouped by file
 * (exported for tests; `make` builds a diagnostic from range and message).
 */
function parseCheckOutput(stdout, make) {
    const byFile = new Map();
    const result = JSON.parse(stdout);
    for (const d of result.diagnostics || []) {
        // easyc positions are 1-based (0 = unknown); columns count code
        // points, which equals UTF-16 units except outside the BMP.
        const line = Math.max(0, (d.line || 1) - 1);
        const col = Math.max(0, (d.col || 1) - 1);
        const endLine = d.endLine ? d.endLine - 1 : line;
        const endCol = d.endLine ? Math.max(0, d.endCol - 1) : col + 1;
        const file = d.file || result.file;
        if (!byFile.has(file)) byFile.set(file, []);
        byFile.get(file).push(make({ line, col, endLine, endCol }, d.message, d.severity));
    }
    return { file: result.file, ok: result.ok, byFile };
}

function makeDiagnostic(r, message, severity) {
    const range = new vscode.Range(r.line, r.col, r.endLine, r.endCol);
    const diag = new vscode.Diagnostic(range, message, SEVERITY[severity] ?? vscode.DiagnosticSeverity.Error);
    diag.source = 'easyc';
    return diag;
}

function check(doc) {
    if (doc.languageId !== 'easyc' || doc.uri.scheme === 'git') return;
    const key = doc.uri.toString();
    const previous = running.get(key);
    if (previous) previous.kill();

    const cfg = config();
    const folder = vscode.workspace.getWorkspaceFolder(doc.uri);
    const fileName = doc.uri.scheme === 'file' ? doc.uri.fsPath : path.basename(doc.uri.path) || 'untitled.ec';
    const args = checkArgs(fileName, cfg, folder && folder.uri.fsPath);
    const version = doc.version;
    const child = spawn(cfg.executable, args, {
        cwd: folder ? folder.uri.fsPath : path.dirname(fileName),
        windowsHide: true,
    });
    running.set(key, child);
    let stdout = '';
    let stderr = '';
    child.stdout.setEncoding('utf8').on('data', (s) => { stdout += s; });
    child.stderr.setEncoding('utf8').on('data', (s) => { stderr += s; });
    child.on('error', (e) => {
        running.delete(key);
        if (e.code === 'ENOENT' && !warnedMissing) {
            warnedMissing = true;
            vscode.window.showWarningMessage(
                `EasyC: cannot run '${cfg.executable}'. Install easyc or set "easyc.executablePath".`);
        }
        log.appendLine(`easyc: ${e.message}`);
    });
    child.on('close', (code) => {
        if (running.get(key) !== child) return; // superseded
        running.delete(key);
        if (doc.isClosed || doc.version !== version) return;
        if (code !== 0 && code !== 65 && code !== 66) {
            log.appendLine(`easyc check exited with ${code}: ${stderr.trim()}`);
        }
        let parsed;
        try {
            parsed = parseCheckOutput(stdout, makeDiagnostic);
        } catch {
            log.appendLine(`easyc check gave no JSON (is easyc older than --json?): ${stderr.trim()}`);
            return;
        }
        // Problems in imported files are shown on the import too, so the
        // reason a file does not compile is always visible in it.
        const own = [];
        for (const [file, diags] of parsed.byFile) {
            if (samePath(file, fileName)) {
                own.push(...diags);
                continue;
            }
            for (const d of diags) {
                if (d.severity !== vscode.DiagnosticSeverity.Error) continue;
                const where = `${path.basename(file)}:${d.range.start.line + 1}:${d.range.start.character + 1}`;
                const range = importRange(doc, file) || new vscode.Range(0, 0, 0, 0);
                own.push(makeDiagnostic(
                    { line: range.start.line, col: range.start.character, endLine: range.end.line, endCol: range.end.character },
                    `in imported file ${where}: ${d.message}`, 'error'));
            }
        }
        collection.set(doc.uri, own);
    });
    child.stdin.on('error', () => { /* the process exited early */ });
    child.stdin.end(doc.getText(), 'utf8');
}

// easyc writes the paths of imported files with '/' separators.
function samePath(a, b) {
    const norm = (p) => (process.platform === 'win32' ? p.replace(/\\/g, '/').toLowerCase() : p);
    return norm(a) === norm(b);
}

// The range of the import statement that names `file`, if there is one.
function importRange(doc, file) {
    const base = path.basename(file).replace(/\.ec$/, '');
    const text = doc.getText();
    const re = /\bimport\s*"([^"]*)"/g;
    let m;
    while ((m = re.exec(text))) {
        if (path.basename(m[1]).replace(/\.ec$/, '') === base) {
            return new vscode.Range(doc.positionAt(m.index), doc.positionAt(m.index + m[0].length));
        }
    }
    return null;
}

function schedule(doc, delay) {
    if (doc.languageId !== 'easyc') return;
    const key = doc.uri.toString();
    clearTimeout(timers.get(key));
    timers.set(key, setTimeout(() => { timers.delete(key); check(doc); }, delay));
}

function activate(context) {
    collection = vscode.languages.createDiagnosticCollection('easyc');
    log = vscode.window.createOutputChannel('EasyC');
    context.subscriptions.push(collection, log);

    context.subscriptions.push(
        vscode.workspace.onDidOpenTextDocument((doc) => schedule(doc, 0)),
        vscode.workspace.onDidChangeTextDocument((e) => {
            const cfg = config();
            if (cfg.checkOn === 'type') schedule(e.document, cfg.delay);
        }),
        vscode.workspace.onDidSaveTextDocument((doc) => schedule(doc, 0)),
        vscode.workspace.onDidCloseTextDocument((doc) => {
            const key = doc.uri.toString();
            clearTimeout(timers.get(key));
            timers.delete(key);
            collection.delete(doc.uri);
        }),
        vscode.workspace.onDidChangeConfiguration((e) => {
            if (!e.affectsConfiguration('easyc')) return;
            warnedMissing = false;
            vscode.workspace.textDocuments.forEach((doc) => schedule(doc, 0));
        }),
        vscode.commands.registerCommand('easyc.run', runActiveFile),
    );
    vscode.workspace.textDocuments.forEach((doc) => schedule(doc, 0));
}

// EasyC: Run File - runs the saved file with `easyc run` in a terminal.
async function runActiveFile() {
    const editor = vscode.window.activeTextEditor;
    if (!editor || editor.document.languageId !== 'easyc') {
        vscode.window.showInformationMessage('EasyC: open an .ec file to run it.');
        return;
    }
    const doc = editor.document;
    if (doc.isUntitled || doc.uri.scheme !== 'file') {
        vscode.window.showInformationMessage('EasyC: save the file before running it.');
        return;
    }
    if (doc.isDirty && !(await doc.save())) return;
    const cfg = config();
    const folder = vscode.workspace.getWorkspaceFolder(doc.uri);
    const args = checkArgs(doc.uri.fsPath, cfg, folder && folder.uri.fsPath)
        .filter((a) => a !== 'check' && a !== '--json' && !a.startsWith('--name=') && a !== '-');
    const terminal = vscode.window.terminals.find((t) => t.name === 'EasyC') ||
        vscode.window.createTerminal('EasyC');
    terminal.show(true);
    const quote = (s) => (/^[\w./:\\=-]+$/.test(s) ? s : JSON.stringify(s));
    terminal.sendText([cfg.executable, 'run', ...args, doc.uri.fsPath].map(quote).join(' '));
}

function deactivate() {
    for (const child of running.values()) child.kill();
    for (const t of timers.values()) clearTimeout(t);
}

module.exports = { activate, deactivate, checkArgs, parseCheckOutput };
