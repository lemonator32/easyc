// typedef aliases are transparent; auto infers from the initializer.

typedef int Vec3[3];
typedef Vec3 Triple;
typedef long Big;

struct Box {
    Vec3 dims;
};

Vec3 scaled(Vec3 v, int k) {
    Vec3 out;
    for (int i = 0; i < v.len; i++) { out[i] = v[i] * k; }
    return out;
}

int main() {
    Vec3 v = {1, 2, 3};
    Triple t = scaled(v, 10);
    print("%d %d %d", t[0], t[1], t[2]);   // expect: 10 20 30
    Big b = 5;
    long l = b;
    print("%d", l * l);                    // expect: 25
    Box box = { .dims = t };
    print("%d", box.dims[1]);              // expect: 20

    auto n = 42;
    auto d = 1.5;
    auto s = "text";
    auto big = 10000000000;
    auto box2 = box;
    box2.dims[0] = -1;
    print("%d %g %s %d %d %d", n, d, s, big, box.dims[0], box2.dims[0]);
    // expect: 42 1.5 text 10000000000 10 -1
    return 0;
}
