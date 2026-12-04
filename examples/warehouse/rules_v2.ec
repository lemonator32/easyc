// Pricing rules, version 2: bulk discounts, and low-stock warnings in the
// report. Loaded by the host while it runs, in place of rules_v1.ec.

const int BULK = 10;         // units from which the discount applies
const int BULK_PERCENT = 15; // the discount

export int quote(Item *it, int qty) {
    if (qty <= 0) throw error{"quantity must be positive", 1};
    if (qty > item_stock(it)) throw error{format("only %d %s in stock", item_stock(it), item_name(it)), 2};
    int total = item_price(it) * qty;
    if (qty >= BULK) total -= total * BULK_PERCENT / 100;
    return total;
}

export void stock_report() {
    Report *r = report_open("stock (rules v2)");
    defer report_close(r);
    for (int i = 0; i < item_count(); i++) {
        Item *it = item_at(i);
        int n = item_stock(it);
        report_line(r, format("%-8s %4d%s", item_name(it), n, n < BULK ? "  LOW" : ""));
    }
}

// Opens a report and forgets to close it: the host's finalizer notices
// when the garbage collector frees it.
export void leaky_report() {
    Report *r = report_open("never closed");
    report_line(r, "this line is never printed");
}
