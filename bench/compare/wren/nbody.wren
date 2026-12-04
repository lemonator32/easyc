// Floating point and object fields: a small n-body simulation (bench/nbody.ec).
class Body {
  construct new(x, y, z, vx, vy, vz, mass) {
    _x = x
    _y = y
    _z = z
    _vx = vx
    _vy = vy
    _vz = vz
    _mass = mass
  }
  x { _x }
  y { _y }
  z { _z }
  vx { _vx }
  vy { _vy }
  vz { _vz }
  mass { _mass }
  x=(v) { _x = v }
  y=(v) { _y = v }
  z=(v) { _z = v }
  vx=(v) { _vx = v }
  vy=(v) { _vy = v }
  vz=(v) { _vz = v }
}

class Main {
  static advance(bodies, dt) {
    var n = bodies.count
    for (i in 0...n) {
      var bi = bodies[i]
      for (j in (i + 1)...n) {
        var bj = bodies[j]
        var dx = bi.x - bj.x
        var dy = bi.y - bj.y
        var dz = bi.z - bj.z
        var d2 = dx * dx + dy * dy + dz * dz
        var mag = dt / (d2 * d2.sqrt)
        bi.vx = bi.vx - dx * bj.mass * mag
        bi.vy = bi.vy - dy * bj.mass * mag
        bi.vz = bi.vz - dz * bj.mass * mag
        bj.vx = bj.vx + dx * bi.mass * mag
        bj.vy = bj.vy + dy * bi.mass * mag
        bj.vz = bj.vz + dz * bi.mass * mag
      }
    }
    for (b in bodies) {
      b.x = b.x + dt * b.vx
      b.y = b.y + dt * b.vy
      b.z = b.z + dt * b.vz
    }
  }

  static energy(bodies) {
    var e = 0
    var n = bodies.count
    for (i in 0...n) {
      var b = bodies[i]
      e = e + 0.5 * b.mass * (b.vx * b.vx + b.vy * b.vy + b.vz * b.vz)
      for (j in (i + 1)...n) {
        var bj = bodies[j]
        var dx = b.x - bj.x
        var dy = b.y - bj.y
        var dz = b.z - bj.z
        e = e - b.mass * bj.mass / (dx * dx + dy * dy + dz * dz).sqrt
      }
    }
    return e
  }

  // Wren has no printf-style formatting: write x with 9 decimals, like "%.9f".
  static fixed9(x) {
    var scaled = (x.abs * 1e9).round
    var whole = (scaled / 1e9).floor
    var frac = (scaled - whole * 1e9).toString
    while (frac.count < 9) frac = "0" + frac
    return (x < 0 ? "-" : "") + whole.toString + "." + frac
  }

  static run() {
    // A heavy star with four light planets on circular orbits (G = 1).
    var bodies = [Body.new(0, 0, 0, 0, 0, 0, 100)]
    for (i in 1..4) {
      var r = 5 * i
      bodies.add(Body.new(r, 0, 0, 0, (100 / r).sqrt, 0.01 * i, 0.001 * i))
    }
    System.print(fixed9(energy(bodies)))
    for (step in 0...200000) advance(bodies, 0.001)
    System.print(fixed9(energy(bodies)))
  }
}

Main.run()
