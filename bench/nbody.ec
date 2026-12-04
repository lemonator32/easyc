// Floating point and struct fields: a small n-body simulation.
struct Body { double x; double y; double z; double vx; double vy; double vz; double mass; };

void advance(Body bodies[], double dt) {
    int n = (int)bodies.len;
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++) {
            double dx = bodies[i].x - bodies[j].x;
            double dy = bodies[i].y - bodies[j].y;
            double dz = bodies[i].z - bodies[j].z;
            double d2 = dx * dx + dy * dy + dz * dz;
            double mag = dt / (d2 * sqrt(d2));
            bodies[i].vx -= dx * bodies[j].mass * mag;
            bodies[i].vy -= dy * bodies[j].mass * mag;
            bodies[i].vz -= dz * bodies[j].mass * mag;
            bodies[j].vx += dx * bodies[i].mass * mag;
            bodies[j].vy += dy * bodies[i].mass * mag;
            bodies[j].vz += dz * bodies[i].mass * mag;
        }
    }
    for (int i = 0; i < n; i++) {
        bodies[i].x += dt * bodies[i].vx;
        bodies[i].y += dt * bodies[i].vy;
        bodies[i].z += dt * bodies[i].vz;
    }
}

double energy(Body bodies[]) {
    double e = 0;
    int n = (int)bodies.len;
    for (int i = 0; i < n; i++) {
        Body b = bodies[i];
        e += 0.5 * b.mass * (b.vx * b.vx + b.vy * b.vy + b.vz * b.vz);
        for (int j = i + 1; j < n; j++) {
            double dx = b.x - bodies[j].x;
            double dy = b.y - bodies[j].y;
            double dz = b.z - bodies[j].z;
            e -= b.mass * bodies[j].mass / sqrt(dx * dx + dy * dy + dz * dz);
        }
    }
    return e;
}

int main() {
    // A heavy star with four light planets on circular orbits (G = 1).
    Body bodies[5];
    bodies[0] = Body{ .mass = 100.0 };
    for (int i = 1; i < 5; i++) {
        double r = 5.0 * (double)i;
        bodies[i] = Body{ .x = r, .vy = sqrt(100.0 / r), .vz = 0.01 * (double)i,
                          .mass = 0.001 * (double)i };
    }
    print("%.9f", energy(bodies));
    for (int step = 0; step < 200000; step++) advance(bodies, 0.001);
    print("%.9f", energy(bodies));
    return 0;
}

// output: -0.040000367
// output: -0.040000361
