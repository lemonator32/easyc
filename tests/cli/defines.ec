// Run with: -D NAME=... -D VERBOSE -D LIMIT=... -D SCALE=... -D BIG=... -D QUIET=false
int main() {
    print("name=[%s] verbose=%s quiet=%s limit=%d scale=%.2f big=%d", NAME,
          VERBOSE ? "yes" : "no", QUIET ? "yes" : "no", LIMIT, SCALE, BIG);
    return 0;
}
