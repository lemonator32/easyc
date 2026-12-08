// Struct member defaults of a struct declared in an imported file.
import "_lib/shapes";

Shape s;
print("%s %d %d", s.name, s.tag, s.:area());   // expect: shape 100 101
print("%d", Shape.area(&s));                   // expect: 101
print("%d", Shape.tag);                        // expect: 100

Shape *h = new Shape{ .name = "box" };
print("%s %d", h->name, h->:area());           // expect: box 101
