// Robot behaviour, scripted in EasyC. The host (robot_host.c) owns the robot
// and provides:
//
//   struct Status { int x; int energy; }   a plain-data struct shared with C
//   const int MAX_ENERGY                   the energy of a full battery
//   typedef void (*AlertFn)(int energy)
//
//   Status robot_status()                  where the robot is, energy left
//   void robot_move(int dx)                move by dx; throws (code 1) without energy
//   void say(string text)                  print a message from the robot
//   void when_low(int below, AlertFn f)    the host calls f when energy drops below
//
// The host calls the functions marked `export`.

const int STEP = 3;

int moves;

export string robot_name() {
    return "Rover-" + to_string(STEP);
}

void low_battery(int energy) {
    say(format("battery low: %d of %d left", energy, MAX_ENERGY));
}

export void setup() {
    when_low(2, low_battery);
}

// Called once per tick: walk toward the target, never overshooting.
export void on_tick(int tick, int target) {
    Status s = robot_status();
    int dx = clamp(target - s.x, -STEP, STEP);
    if (dx == 0) {
        say(format("tick %d: holding at %d", tick, s.x));
        return;
    }
    try {
        robot_move(dx);
        moves++;
        s = robot_status();
        say(format("tick %d: moved %+d to %d (energy %d)", tick, dx, s.x, s.energy));
    } catch (error e) {
        say(format("tick %d: cannot move: %s", tick, e.message));
    }
}

export int score(int hits, double seconds) {
    if (seconds <= 0.0) throw error{"seconds must be positive", 2};
    return hits * 100 - (int)(seconds * 10.0) - moves;
}
