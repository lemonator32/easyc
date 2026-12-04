-- Integer arithmetic, comparisons and branches in nested loops (bench/loops.ec).
local sum = 0
for i = 0, 2999 do
  for j = 0, 2999 do
    if (i ~ j) % 3 == 0 then sum = sum + i - j
    else sum = sum + 1 end
  end
end
print(sum)
