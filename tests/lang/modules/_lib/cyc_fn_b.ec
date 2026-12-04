import "cyc_fn_a";
// Calling a function of a file that is not initialized yet is fine, but that
// function cannot use its file's globals.
export int b_total = base_plus(1);
