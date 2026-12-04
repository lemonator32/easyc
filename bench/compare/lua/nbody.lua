-- Floating point and record fields: a small n-body simulation (bench/nbody.ec).
local sqrt = math.sqrt

local function advance(bodies, dt)
  local n = #bodies
  for i = 1, n do
    local bi = bodies[i]
    for j = i + 1, n do
      local bj = bodies[j]
      local dx = bi.x - bj.x
      local dy = bi.y - bj.y
      local dz = bi.z - bj.z
      local d2 = dx * dx + dy * dy + dz * dz
      local mag = dt / (d2 * sqrt(d2))
      bi.vx = bi.vx - dx * bj.mass * mag
      bi.vy = bi.vy - dy * bj.mass * mag
      bi.vz = bi.vz - dz * bj.mass * mag
      bj.vx = bj.vx + dx * bi.mass * mag
      bj.vy = bj.vy + dy * bi.mass * mag
      bj.vz = bj.vz + dz * bi.mass * mag
    end
  end
  for i = 1, n do
    local b = bodies[i]
    b.x = b.x + dt * b.vx
    b.y = b.y + dt * b.vy
    b.z = b.z + dt * b.vz
  end
end

local function energy(bodies)
  local e = 0.0
  local n = #bodies
  for i = 1, n do
    local b = bodies[i]
    e = e + 0.5 * b.mass * (b.vx * b.vx + b.vy * b.vy + b.vz * b.vz)
    for j = i + 1, n do
      local bj = bodies[j]
      local dx = b.x - bj.x
      local dy = b.y - bj.y
      local dz = b.z - bj.z
      e = e - b.mass * bj.mass / sqrt(dx * dx + dy * dy + dz * dz)
    end
  end
  return e
end

-- A heavy star with four light planets on circular orbits (G = 1).
local bodies = { { x = 0.0, y = 0.0, z = 0.0, vx = 0.0, vy = 0.0, vz = 0.0, mass = 100.0 } }
for i = 1, 4 do
  local r = 5.0 * i
  bodies[i + 1] = { x = r, y = 0.0, z = 0.0, vx = 0.0, vy = sqrt(100.0 / r), vz = 0.01 * i,
                    mass = 0.001 * i }
end
print(string.format("%.9f", energy(bodies)))
for step = 1, 200000 do advance(bodies, 0.001) end
print(string.format("%.9f", energy(bodies)))
