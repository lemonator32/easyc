import "cyc_a";
// cyc_b is initialized before cyc_a (cyc_a imports it), so a_val is not
// ready yet.
export int b_val = a_val + 1;
