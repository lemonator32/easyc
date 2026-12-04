// to_bytes and from_bytes: the little-endian C layout, with zero padding,
// for every kind of plain data; invalid values are refused.

enum Kind { SMALL = 1, LARGE = 70000 };

struct Inner { byte b; int16 s; };

struct Rec {
    bool on;
    int id;
    double score;
    char c;
    Kind k;
    Inner in[2];
    float f;
    long big;
};

int main() {
    Rec r = { .on = true, .id = -2, .score = 1.5, .c = 'é', .k = LARGE,
              .in = { {1, -1}, {255, 300} }, .f = 0.25, .big = -1 };
    Bytes b = to_bytes(r);
    print("%d %d", b.len, sizeof(Rec));
    // expect: 48 48
    print("%s", bytes_to_hex(b));
    // expect: 01000000feffffff000000000000f83fe9000000701101000100ffffff002c010000803e00000000ffffffffffffffff

    Rec back;
    print("%s %s", from_bytes(b, &back) ? "ok" : "bad", back == r ? "equal" : "different");
    // expect: ok equal

    // Scalars and arrays on their own.
    print("%s %s %s %s", bytes_to_hex(to_bytes(1)), bytes_to_hex(to_bytes((uint16)258)),
          bytes_to_hex(to_bytes(-1.0)), bytes_to_hex(to_bytes(false)));
    // expect: 01000000 0201 000000000000f0bf 00
    int arr[3] = {1, 2, 3};
    print("%s", bytes_to_hex(to_bytes(arr)));
    // expect: 010000000200000003000000
    print("%s", bytes_to_hex(to_bytes((ulong)18446744073709551615)));
    // expect: ffffffffffffffff
    ulong u;
    from_bytes(to_bytes((ulong)18446744073709551615), &u);
    int8 neg;
    from_bytes(to_bytes((int8)-128), &neg);
    print("%d %d", u == 18446744073709551615 ? 1 : 0, neg);
    // expect: 1 -128

    // NaN keeps its bits.
    double nan = 0.0 / 0.0;
    double nb;
    from_bytes(to_bytes(nan), &nb);
    print("%s %s", is_nan(nb) ? "nan" : "number", to_bytes(nb) == to_bytes(nan) ? "same bits" : "changed");
    // expect: nan same bits

    // Padding is ignored when decoding.
    BytesBuilder bb;
    bb_append(&bb, b[0:1]);
    bb_append_byte(&bb, 0xaa); // padding after 'on'
    bb_append(&bb, b[2:]);
    Rec padded;
    print("%s %s", from_bytes(bb_to_bytes(&bb), &padded) ? "ok" : "bad", padded == r ? "equal" : "different");
    // expect: ok equal

    // Invalid values: false, and nothing is stored.
    Rec target = { .id = 99 };
    bb_clear(&bb);
    bb_append_byte(&bb, 2); // bool 2
    bb_append(&bb, b[1:]);
    print("%s %d", from_bytes(bb_to_bytes(&bb), &target) ? "ok" : "invalid", target.id);
    // expect: invalid 99
    Kind kd = SMALL;
    print("%s %d", from_bytes(to_bytes(2), &kd) ? "ok" : "invalid", (int)kd);
    // expect: invalid 1
    print("%s %d", from_bytes(to_bytes(70000), &kd) ? "ok" : "invalid", (int)kd);
    // expect: ok 70000
    char ch = 'a';
    print("%s %s %c", from_bytes(to_bytes(0xD800), &ch) ? "ok" : "invalid",
          from_bytes(to_bytes(0x110000), &ch) ? "ok" : "invalid", ch);
    // expect: invalid invalid a
    print("%s %c", from_bytes(to_bytes(0x1F600), &ch) ? "ok" : "invalid", ch);
    // expect: ok 😀

    // A wrong length is an error.
    try { from_bytes(b[0:47], &back); } catch (error e) { print("%s", e.message); }
    // expect: from_bytes: the data has 47 bytes, but the value needs 48
    int *none = NULL;
    try { from_bytes(to_bytes(1), none); } catch (error e) { print("%s", e.message); }
    // expect: null pointer dereference

    // Records in sequence, decoded through slices.
    BytesBuilder all;
    for (int i = 0; i < 3; i++) bb_append(&all, to_bytes(Inner{ (byte)i, (int16)(i * 100) }));
    Bytes data = bb_to_bytes(&all);
    int n = sizeof(Inner);
    for (int i = 0; i < data.len; i += n) {
        Inner x;
        from_bytes(data[i:i + n], &x);
        print("%d %d", x.b, x.s);
    }
    // expect: 0 0
    // expect: 1 100
    // expect: 2 200
    return 0;
}
