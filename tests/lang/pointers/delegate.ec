// [[delegate]]: '.:' and '->:' look up methods the struct lacks in its
// delegate member, so structs can share a vtable.

typedef void (*SpeakFn)(Animal *self);
typedef void (*MoveFn)(Animal *self, int amount);
typedef int (*AgeFn)(Animal *self);

struct AnimalVtable {
    SpeakFn speak;
    MoveFn move;
    AgeFn age_in_months;
};

struct Animal {
    [[delegate]] AnimalVtable *vptr;
    int age;
    int pos;
    AgeFn age_in_months; // found before the delegate is consulted
};

void Animal_speak(Animal *self) { print("animal aged %d speaks", self->age); }
void Animal_move(Animal *self, int amount) { self->pos += amount; }
int vtable_months(Animal *self) { return -1; }
int own_months(Animal *self) { return self->age * 12; }

// A two-level chain: Dog -> Animal -> AnimalVtable.
typedef void (*DogSpeakFn)(Dog *self);

struct DogVtable {
    DogSpeakFn speak;
};

struct Dog {
    [[delegate]] DogBase *base;
    string name;
};

struct DogBase {
    [[delegate]] DogVtable *vptr;
};

void Dog_speak(Dog *self) { print("%s barks", self->name); }

int calls = 0;

Animal *pick(Animal *a) {
    calls++;
    return a;
}

int main() {
    AnimalVtable vtable = {
        .speak = Animal_speak,
        .move = Animal_move,
        .age_in_months = vtable_months,
    };
    Animal animal = {.vptr = &vtable, .age = 5, .age_in_months = own_months};

    animal.:speak();
    // expect: animal aged 5 speaks
    animal.:move(3);
    animal.:move(4);
    print("%d", animal.pos);
    // expect: 7
    print("%d", animal.:age_in_months());
    // expect: 60

    Animal *p = &animal;
    p->:move(-2);
    print("%d", p->pos);
    // expect: 5

    // the receiver is evaluated once
    pick(p)->:speak();
    // expect: animal aged 5 speaks
    print("%d", calls);
    // expect: 1

    // the same as writing the call out
    animal.vptr->speak(&animal);
    // expect: animal aged 5 speaks

    DogVtable dv = {.speak = Dog_speak};
    DogBase db = {.vptr = &dv};
    Dog d = {.base = &db, .name = "Rex"};
    d.:speak();
    // expect: Rex barks

    Animal stray = {.age = 1};
    try {
        stray.:speak();
    } catch (error e) {
        print("caught");
    }
    // expect: caught
    return 0;
}
