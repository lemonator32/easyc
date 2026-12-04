// Array indexing: the sieve of Eratosthenes, repeated (bench/sieve.ec).
class Main {
  static run() {
    var count = 0
    var composite = []
    for (round in 0...10) {
      composite.clear()
      for (i in 0...1000000) composite.add(false)
      count = 0
      for (i in 2...1000000) {
        if (!composite[i]) {
          count = count + 1
          var j = i * 2
          while (j < 1000000) {
            composite[j] = true
            j = j + i
          }
        }
      }
    }
    System.print(count)
  }
}

Main.run()
