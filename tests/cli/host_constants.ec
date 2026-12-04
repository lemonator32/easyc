// The CLI tells scripts which platform they run on.
int main() {
    int n = 0;
    if (HOST_WINDOWS) n++;
    if (HOST_MACOS) n++;
    if (HOST_LINUX) n++;
    if (HOST_WASM) n++;
    print("platforms: %d", n);
    return 0;
}
