// Type declarations for easyc.mjs.

/** Values that cross between JavaScript and EasyC. Bytes values are Uint8Arrays. */
export type EasyCValue = boolean | number | bigint | string | Uint8Array;

export interface EasyCOptions {
    /** Cap on the bytes the state allocates (0 or omitted: unlimited). */
    memoryLimit?: number;
    /** Instructions per run (calls and loop iterations count; 0 or omitted: unlimited). */
    instructionLimit?: number;
    /**
     * What happens when a run uses up instructionLimit: 'error' stops it
     * (EasyCError, status 'limit'); 'yield' suspends it, and callAsync /
     * runMainAsync / evalAsync resume it after giving the event loop a turn.
     * Default 'error'.
     */
    limitMode?: 'error' | 'yield';
    /**
     * Receives print output as text. Default: process.stdout in Node,
     * console.log (line by line) elsewhere. null discards it.
     */
    stdout?: ((text: string) => void) | null;
    /** Receives error traces. Default: process.stderr or console.error. null discards them. */
    stderr?: ((text: string) => void) | null;
    /**
     * Source of loadFile() and `import`: return the file's text, or
     * null/undefined if there is no such file. Must be synchronous (fetch
     * files before loading them). Without it, imports fail.
     */
    readFile?: (path: string) => string | null | undefined;
    /** Directories searched for imports not found next to the importing file. */
    searchPaths?: string[];
    /** Collect garbage at every allocation (very slow; a debugging aid). */
    gcStress?: boolean;
    /**
     * Passed to the Emscripten module factory the first time any state is
     * created, e.g. { locateFile } or { wasmBinary }.
     */
    moduleArg?: Record<string, unknown>;
}

export interface EasyCDiagnostic {
    severity: 'error' | 'warning' | 'note';
    file?: string;
    /** 1-based; 0 if unknown. */
    line: number;
    col: number;
    endLine: number;
    endCol: number;
    message: string;
    /** "file:line:col: error: message" with a source snippet. */
    text: string;
}

export class EasyCError extends Error {
    status: 'load' | 'runtime' | 'memory' | 'limit' | 'arg';
    diagnostics: EasyCDiagnostic[];
    /** Runtime errors: the error's code (-1 for errors raised by the runtime). */
    code?: number;
    /** Runtime errors: "    at fn (file:line:col)" lines, innermost first. */
    trace?: string;
    file?: string;
    line?: number;
    col?: number;
}

export class EasyC {
    static create(options?: EasyCOptions): Promise<EasyC>;
    readonly version: string;
    readonly memoryUsed: number;
    load(name: string, src: string): EasyCModule;
    loadFile(path: string): EasyCModule;
    declare(decls: string): void;
    registerNative(prototype: string, fn: (...args: EasyCValue[]) => EasyCValue | void): void;
    session(): EasyCSession;
    interrupt(): void;
    collectGarbage(): void;
    close(): void;
    [Symbol.dispose](): void;
}

export class EasyCModule {
    readonly name: string;
    /** Results are numbers, except integers outside Number's safe range (bigint). */
    call(name: string, ...args: EasyCValue[]): EasyCValue | undefined;
    callAsync(name: string, ...args: EasyCValue[]): Promise<EasyCValue | undefined>;
    /** Run the script's top-level code if it has not run yet (load() runs nothing). */
    initModule(): void;
    initModuleAsync(): Promise<void>;
    /** Top-level code, then main if there is one; returns main's exit code (0 without main). */
    runMain(args?: string[]): number;
    runMainAsync(args?: string[]): Promise<number>;
    disassemble(func?: string): string;
}

export type EasyCEvalResult =
    | { complete: false }
    | { complete: true; value: string | undefined; type: string | undefined };

export class EasyCSession {
    eval(src: string): EasyCEvalResult;
    evalAsync(src: string): Promise<EasyCEvalResult>;
    type(expr: string): string;
    load(path: string): void;
    disassemble(name: string): string;
    reset(): void;
    close(): void;
    [Symbol.dispose](): void;
}

export default EasyC;
