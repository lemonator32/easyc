// Function calls through a value and swaps: quicksort with a comparator (bench/sort.ec).
class Main {
  static quicksort(xs, lo, hi, cmp) {
    while (lo < hi) {
      var pivot = xs[((lo + hi) / 2).floor]
      var i = lo
      var j = hi
      while (i <= j) {
        while (cmp.call(xs[i], pivot) < 0) i = i + 1
        while (cmp.call(xs[j], pivot) > 0) j = j - 1
        if (i <= j) {
          var t = xs[i]
          xs[i] = xs[j]
          xs[j] = t
          i = i + 1
          j = j - 1
        }
      }
      if (j - lo < hi - i) {
        quicksort(xs, lo, j, cmp)
        lo = i
      } else {
        quicksort(xs, i, hi, cmp)
        hi = j
      }
    }
  }

  static run() {
    // Wren numbers are doubles, so the 32-bit multiply of the random number
    // generator is split in two to stay exact.
    var aHigh = (1103515245 / 65536).floor
    var aLow = 1103515245 % 65536
    var xs = []
    var seed = 12345
    for (i in 0...300000) {
      var product = ((seed * aHigh) % 65536) * 65536 + seed * aLow
      seed = (product + 12345) % 4294967296
      xs.add((seed / 256).floor % 1000000)
    }
    quicksort(xs, 0, xs.count - 1, Fn.new {|a, b| a - b })
    for (i in 1...xs.count) {
      if (xs[i - 1] > xs[i]) Fiber.abort("sorted")
    }
    System.print("%(xs[0]) %(xs[150000]) %(xs[299999])")
  }
}

Main.run()
