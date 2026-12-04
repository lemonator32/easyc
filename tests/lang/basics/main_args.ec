// main may take its command-line arguments as a slice of strings.
int main(string args[]) {
    print("%d", args.len);       // expect: 0
    return args.len;
}
