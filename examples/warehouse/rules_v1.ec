// Pricing rules, version 1. The host (warehouse_host.c) provides:
//
//   struct Item                              a handle: scripts hold Item *
//   Item *find_item(string name)             NULL if there is no such item
//   string item_name(Item *it)
//   int item_price(Item *it)                 list price in cents
//   int item_stock(Item *it)
//   int item_count()                         items are numbered 0 .. item_count() - 1
//   Item *item_at(int i)
//   void restock(Item *it, int count)
//
//   struct Report                            a resource: open until closed
//   Report *report_open(string title)
//   void report_line(Report *r, string line)
//   void report_close(Report *r)             the host prints it
//
// The host calls the exported functions, and loads a newer version of this
// file while it runs (rules_v2.ec).

// The price in cents of `qty` units of an item.
export int quote(Item *it, int qty) {
    if (qty <= 0) throw error{"quantity must be positive", 1};
    if (qty > item_stock(it)) throw error{format("only %d %s in stock", item_stock(it), item_name(it)), 2};
    return item_price(it) * qty;
}

// A report of every item in stock.
export void stock_report() {
    Report *r = report_open("stock (rules v1)");
    defer report_close(r);
    for (int i = 0; i < item_count(); i++) {
        Item *it = item_at(i);
        report_line(r, format("%-8s %4d", item_name(it), item_stock(it)));
    }
}
