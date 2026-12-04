// Bytes and BytesBuilder (docs/SERIALIZATION.md): building, reading, slicing,
// iterating, comparing, and converting to and from text.

int main() {
    Bytes empty;
    print("%d [%s]", empty.len, bytes_to_hex(empty));
    // expect: 0 []

    BytesBuilder bb;
    bb_append_byte(&bb, 0);
    bb_append_byte(&bb, 0x7f);
    bb_append_byte(&bb, 255);
    bb_append(&bb, string_to_bytes("é"));
    print("%d", bb_len(&bb));
    // expect: 5
    Bytes b = bb_to_bytes(&bb);
    print("%d %s %d %d", b.len, bytes_to_hex(b), b[2], b[4]);
    // expect: 5 007fffc3a9 255 169

    // Slices share the buffer and are Bytes themselves.
    Bytes mid = b[1:3];
    print("%s %s %s", bytes_to_hex(mid), bytes_to_hex(b[3:]), bytes_to_hex(b[:0]));
    // expect: 7fff c3a9 

    int sum = 0;
    for (byte x : b) sum += x;
    long wide = 0;
    for (long x : mid) wide += x;
    print("%d %d", sum, wide);
    // expect: 746 382

    // Equality compares contents.
    BytesBuilder other;
    bb_append(&other, b[0:3]);
    bb_append(&other, b[3:5]);
    print("%s %s %s", bb_to_bytes(&other) == b ? "equal" : "different",
          b != mid ? "different" : "equal", empty == b[0:0] ? "equal" : "different");
    // expect: equal different equal

    // A builder can be cleared and reused; earlier Bytes are unaffected.
    bb_clear(&bb);
    bb_append_byte(&bb, 1);
    print("%s %s", bytes_to_hex(bb_to_bytes(&bb)), bytes_to_hex(b));
    // expect: 01 007fffc3a9

    // Text and bytes convert explicitly; invalid UTF-8 is refused.
    string text = "unset";
    print("%s %s", bytes_to_string(b[3:5], &text) ? "valid" : "invalid", text);
    // expect: valid é
    print("%s %s", bytes_to_string(b, &text) ? "valid" : "invalid", text);
    // expect: invalid é
    BytesBuilder bad;
    bb_append_byte(&bad, 0xed); // a surrogate, U+D800
    bb_append_byte(&bad, 0xa0);
    bb_append_byte(&bad, 0x80);
    print("%s", bytes_to_string(bb_to_bytes(&bad), &text) ? "valid" : "invalid");
    // expect: invalid
    bb_clear(&bad);
    bb_append_byte(&bad, 0xc0); // an overlong encoding of '/'
    bb_append_byte(&bad, 0xaf);
    print("%s", bytes_to_string(bb_to_bytes(&bad), &text) ? "valid" : "invalid");
    // expect: invalid
    print("%s", bytes_to_string(string_to_bytes("✓ ok"), &text) ? text : "invalid");
    // expect: ✓ ok

    try { print("%d", b[5]); } catch (error e) { print("%s", e.message); }
    // expect: index 5 is out of range for Bytes of length 5
    try { Bytes x = b[2:9]; } catch (error e) { print("%s", e.message); }
    // expect: slice [2:9] is out of range for Bytes of length 5
    return 0;
}
