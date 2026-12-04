// Integer arithmetic, comparisons and branches in nested loops (bench/loops.ec).
// The code is in a method so its variables are locals, not module variables.
class Main {
  static run() {
    var sum = 0
    for (i in 0...3000) {
      for (j in 0...3000) {
        if ((i ^ j) % 3 == 0) {
          sum = sum + i - j
        } else {
          sum = sum + 1
        }
      }
    }
    System.print(sum)
  }
}

Main.run()
