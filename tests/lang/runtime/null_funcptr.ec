// throws: call through a NULL function pointer
typedef int (*F)(int);
int main() {
    F f = NULL;
    return f(1);
}
