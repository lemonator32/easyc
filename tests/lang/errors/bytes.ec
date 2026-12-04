// Misusing Bytes, to_bytes and from_bytes is a load-time error.

struct Named { string name; };

int main() {
    Bytes b;
    string s = b;                    // error: 7:16 cannot convert 'Bytes' to 'string'
    Bytes c = "text";                // error: 8:15 cannot convert
    b[0] = 1;                        // error: 9:5 Bytes are immutable
    Bytes d = b + b;                 // error: 10:15 join them with a BytesBuilder
    print("%s", b);                  // error: 11:17 format it with bytes_to_hex
    Bytes e = to_bytes(Named{});     // error: 12:24 to_bytes needs a plain-data type
    Named n;
    from_bytes(b, &n);               // error: 14:19 from_bytes needs a plain-data type
    const int *k = NULL;
    from_bytes(b, k);                // error: 16:19 it points to const
    int x;
    from_bytes(s, &x);               // error: 18:16 cannot convert 'string' to 'Bytes'
    from_bytes(b, x);                // error: 19:19 from_bytes needs a pointer
    return 0;
}
