-- Function calls through a value and swaps: quicksort with a comparator (bench/sort.ec).
-- Lua arrays start at 1; the pivot (lo + hi) // 2 picks the same element as
-- the 0-based original.
local function ascending(a, b) return a - b end

local function quicksort(xs, lo, hi, cmp)
  while lo < hi do
    local pivot = xs[(lo + hi) // 2]
    local i, j = lo, hi
    while i <= j do
      while cmp(xs[i], pivot) < 0 do i = i + 1 end
      while cmp(xs[j], pivot) > 0 do j = j - 1 end
      if i <= j then
        xs[i], xs[j] = xs[j], xs[i]
        i = i + 1; j = j - 1
      end
    end
    if j - lo < hi - i then quicksort(xs, lo, j, cmp); lo = i
    else quicksort(xs, i, hi, cmp); hi = j end
  end
end

local xs = {}
local seed = 12345
for i = 1, 300000 do
  seed = (seed * 1103515245 + 12345) & 0xFFFFFFFF
  xs[i] = (seed >> 8) % 1000000
end
quicksort(xs, 1, #xs, ascending)
for i = 2, #xs do assert(xs[i - 1] <= xs[i], "sorted") end
print(string.format("%d %d %d", xs[1], xs[150001], xs[300000]))
