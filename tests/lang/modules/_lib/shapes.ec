// An exported struct with defaults (spec 3.8.1), for modules/defaults.ec.

int made = 0;
int next_tag() { made++; return made * 100; }

export struct Shape {
    string name = "shape";
    int tag = next_tag();        // computed once, when this file is initialized
    int area(const Shape *self) {
        return self->tag + 1;
    }
};
