// Errors in imported files name that file.
import "_lib/broken";

int main() {
    return broken();
}
// error: _lib/broken.ec:2:12 cannot convert
