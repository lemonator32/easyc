// Robot behaviour, scripted in EasyC. The host (robot_host.c) owns the robot
// and provides these functions:
//
//   int  robot_x()               current position
//   int  robot_energy()          energy left
//   void robot_move(int dx)      move by dx; throws (code 1) without energy
//   void say(string text)        print a message from the robot
//
// The host calls the functions marked `export`.

const int STEP = 3;

int moves;

export string robot_name() {
    return "Rover-" + to_string(STEP);
}

// Called once per tick: walk toward the target, never overshooting.
export void on_tick(int tick, int target) {
    int dx = clamp(target - robot_x(), -STEP, STEP);
    if (dx == 0) {
        say(format("tick %d: holding at %d", tick, robot_x()));
        return;
    }
    try {
        robot_move(dx);
        moves++;
        say(format("tick %d: moved %+d to %d (energy %d)", tick, dx, robot_x(), robot_energy()));
    } catch (error e) {
        say(format("tick %d: cannot move: %s", tick, e.message));
    }
}

export int score(int hits, double seconds) {
    if (seconds <= 0.0) throw error{"seconds must be positive", 2};
    return hits * 100 - (int)(seconds * 10.0) - moves;
}
