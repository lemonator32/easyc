import "counter";   // relative to this file
export int a_value = counter_next();
export int from_a() { return counter_next(); }
