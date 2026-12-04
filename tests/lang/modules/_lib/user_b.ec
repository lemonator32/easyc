import "./counter.ec";
export int b_value = counter_next();
export int from_b() { return counter_next(); }
