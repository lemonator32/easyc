-- Maps: integer keys and string keys, with Lua tables (bench/maps.ec).
local sq = {}
for i = 0, 199999 do sq[i * 7] = i end
local sum = 0
for round = 1, 20 do
  for i = 0, 199999 do sum = sum + sq[i * 7] end
end
for i = 0, 199999, 4 do sq[i * 7] = sq[i * 7] + 1 end
local n = 200000
for i = 0, 199999, 2 do sq[i * 7] = nil; n = n - 1 end
for k, v in pairs(sq) do sum = sum + v end
print(n .. " " .. sum)

local words = {}
for i = 0, 999 do words[i + 1] = "word" .. i end
local counts, ncounts = {}, 0
for i = 0, 1499999 do
  local w = words[(i * 31 + i // 1000) % 1000 + 1]
  if counts[w] == nil then counts[w] = 0; ncounts = ncounts + 1 end
  counts[w] = counts[w] + 1
end
local weighted = 0
for w, c in pairs(counts) do weighted = weighted + c * #w end
print(ncounts .. " " .. weighted)
