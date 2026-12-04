// The script for the embedding comparison (see wren_host.c).
// Wren's native functions are foreign methods of a class.

class Game {
  foreign static logLine(msg)
  foreign static hostAdd(a, b)

  static score(name, seconds) {
    logLine("scoring " + name)
    if (seconds <= 0) Fiber.abort("seconds must be positive")
    return hostAdd(100, 300 - seconds)
  }

  static inc(x) { x + 1 }

  static sumNative(n) {
    var total = 0
    for (i in 0...n) total = hostAdd(total, 1)
    return total
  }
}
