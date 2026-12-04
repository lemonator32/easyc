// Strings and the collector: building, concatenating and comparing (bench/strings.ec).
// Wren has no string builder: a list of parts plays its role (joined with
// List.join), with the length kept alongside, as sb_len reports it.
class Main {
  static run() {
    var parts = []
    var len = 0
    var matches = 0
    for (i in 0...1000000) {
      var s = "item-" + (i % 1000).toString
      if (s == "item-500") matches = matches + 1
      parts.add(s)
      len = len + s.bytes.count
      if (len > 10000) {
        parts.clear()
        len = 0
      }
    }
    System.print("%(matches) %(len)")
  }
}

Main.run()
