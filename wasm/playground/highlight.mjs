// highlight.mjs - syntax highlighting for the playground's editor. It scans
// the way src/front/lexer.c does (block comments do not nest, string and
// character literals end at a newline) and uses the word lists of the VS Code
// grammar (editors/vscode/syntaxes/easyc.tmLanguage.json).

const KEYWORDS = new Set([
    'if', 'else', 'for', 'while', 'do', 'switch', 'case', 'default', 'break', 'continue',
    'fallthrough', 'return', 'goto', 'try', 'catch', 'throw', 'defer', 'import', 'export',
    'new', 'sizeof', 'struct', 'enum', 'typedef', 'auto', 'const',
]);
const TYPES = new Set([
    'void', 'bool', 'string', 'char', 'int8', 'int16', 'int32', 'int64', 'uint8', 'uint16',
    'uint32', 'uint64', 'int', 'uint', 'long', 'ulong', 'byte', 'float', 'double',
    'Arena', 'Bytes', 'BytesBuilder', 'error', 'StringBuilder',
]);
const CONSTANTS = new Set([
    'true', 'false', 'NULL', 'HOST_WINDOWS', 'HOST_MACOS', 'HOST_LINUX', 'HOST_WASM',
]);
const BUILTINS = new Set([
    'abs', 'acos', 'arena_create', 'arena_destroy', 'arena_reset', 'array_clear', 'array_insert',
    'array_pop', 'array_push', 'array_remove', 'asin', 'assert', 'atan', 'bb_append',
    'bb_append_byte', 'bb_clear', 'bb_len', 'bb_to_bytes', 'bytes_to_hex', 'bytes_to_string',
    'ceil', 'clamp', 'copy', 'cos', 'exp', 'floor', 'fmod', 'format', 'from_bytes', 'hypot',
    'is_inf', 'is_nan', 'log', 'map_clear', 'map_get', 'map_has', 'map_remove', 'max', 'min',
    'parse_double', 'parse_int', 'pow', 'print', 'round', 'sb_append', 'sb_append_char',
    'sb_appendf', 'sb_clear', 'sb_len', 'sb_to_string', 'sin', 'sqrt', 'string_compare',
    'string_contains', 'string_ends_with', 'string_find', 'string_join', 'string_repeat',
    'string_replace', 'string_split', 'string_starts_with', 'string_to_bytes',
    'string_to_lower', 'string_to_upper', 'string_trim', 'tan', 'to_bytes', 'to_string', 'trunc',
    'wrapping_add', 'wrapping_mul', 'wrapping_sub',
]);

const IDENT = /[A-Za-z_][A-Za-z0-9_]*/y;
const NUMBER = /0[xXbBoO][A-Za-z0-9_]*|(?:[0-9][0-9_]*(?:\.(?!\.)[0-9_]*)?|\.[0-9][0-9_]*)(?:[eE][+-]?[0-9]+)?[A-Za-z0-9_]*/y;
const ESCAPE = /\\(?:[ntr0\\"']|x[0-9A-Fa-f]{2}|u\{[0-9A-Fa-f]{1,6}\})/y;
const FORMAT = /%(?:%|[-+ 0#]*[0-9]*(?:\.[0-9]+)?[a-zA-Z])/y;
const OPERATOR = /->|\.\.\.?|<<=|>>=|\+\+|--|&&|\|\||[-+*/%&|^=!<>]=?|[~?:.]/y;
const SPACE = /\s*/y;

function at(re, src, i) {
    re.lastIndex = i;
    const m = re.exec(src);
    return m ? m[0] : '';
}

/**
 * Split src into tokens [{ cls, text }] that cover it exactly; cls is null
 * for text that is not highlighted (spaces, punctuation, plain identifiers).
 * Classes: com, kw, type, const, num, str, esc, fmt, fn, call, op, bad.
 */
export function tokenize(src) {
    const out = [];
    const push = (cls, text) => {
        const last = out[out.length - 1];
        if (last && last.cls === cls) last.text += text;
        else out.push({ cls, text });
    };
    let i = 0;
    let typeNameNext = false; // after struct or enum
    while (i < src.length) {
        const c = src[i];
        const rest2 = src.slice(i, i + 2);
        if (rest2 === '//') {
            const end = src.indexOf('\n', i);
            const j = end < 0 ? src.length : end;
            push('com', src.slice(i, j));
            i = j;
        } else if (rest2 === '/*') {
            const end = src.indexOf('*/', i + 2);
            const j = end < 0 ? src.length : end + 2;
            push(end < 0 ? 'bad' : 'com', src.slice(i, j));
            i = j;
        } else if (c === '"' || c === "'") {
            i = quoted(src, i, c, push);
        } else if (/[A-Za-z_]/.test(c)) {
            const word = at(IDENT, src, i);
            const j = i + word.length;
            const callNext = src[j + at(SPACE, src, j).length] === '(';
            let cls = null;
            if (typeNameNext) cls = 'type';
            else if (KEYWORDS.has(word)) cls = 'kw';
            else if (TYPES.has(word)) cls = 'type';
            else if (CONSTANTS.has(word)) cls = 'const';
            else if (callNext) cls = BUILTINS.has(word) ? 'fn' : 'call';
            typeNameNext = word === 'struct' || word === 'enum';
            push(cls, word);
            i = j;
            continue;
        } else if (/[0-9]/.test(c) || (c === '.' && /[0-9]/.test(src[i + 1] || ''))) {
            const num = at(NUMBER, src, i);
            push('num', num);
            i += num.length;
        } else {
            const op = at(OPERATOR, src, i);
            if (op) {
                push('op', op);
                i += op.length;
            } else {
                push(null, c);
                i++;
            }
            if (/\s/.test(c)) continue; // keep typeNameNext across spaces
        }
        typeNameNext = false;
    }
    return out;
}

// A string or character literal from src[i]; returns the index after it.
function quoted(src, i, quote, push) {
    const isString = quote === '"';
    let j = i + 1;
    let start = i;
    const flush = (cls) => { if (j > start) push(cls, src.slice(start, j)); start = j; };
    for (;;) {
        if (j >= src.length || src[j] === '\n') {
            flush('bad'); // unterminated, as the compiler reports it
            return j;
        }
        if (src[j] === quote) {
            j++;
            flush('str');
            return j;
        }
        if (src[j] === '\\') {
            flush('str');
            const esc = at(ESCAPE, src, j);
            if (esc) {
                j += esc.length;
                flush('esc');
            } else {
                j += src[j + 1] === undefined || src[j + 1] === '\n' ? 1 : 2;
                flush('bad');
            }
        } else if (isString && src[j] === '%' && at(FORMAT, src, j)) {
            flush('str');
            j += at(FORMAT, src, j).length;
            flush('fmt');
        } else {
            j++;
        }
    }
}
