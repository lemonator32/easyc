// Maps: integer keys and string keys, with Wren maps (bench/maps.ec).
class Main {
  static run() {
    var sq = {}
    for (i in 0...200000) sq[i * 7] = i
    var sum = 0
    for (round in 0...20) {
      for (i in 0...200000) sum = sum + sq[i * 7]
    }
    var i = 0
    while (i < 200000) {
      sq[i * 7] = sq[i * 7] + 1
      i = i + 4
    }
    i = 0
    while (i < 200000) {
      sq.remove(i * 7)
      i = i + 2
    }
    for (v in sq.values) sum = sum + v
    System.print("%(sq.count) %(sum)")

    var words = []
    for (j in 0...1000) words.add("word%(j)")
    var counts = {}
    for (j in 0...1500000) {
      var w = words[(j * 31 + (j / 1000).floor) % 1000]
      if (!counts.containsKey(w)) counts[w] = 0
      counts[w] = counts[w] + 1
    }
    var weighted = 0
    for (w in counts.keys) weighted = weighted + counts[w] * w.count
    System.print("%(counts.count) %(weighted)")
  }
}

Main.run()
