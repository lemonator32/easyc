-- Array indexing: the sieve of Eratosthenes, repeated (bench/sieve.ec).
-- Lua arrays start at 1, so element k is stored at index k + 1.
local count = 0
for round = 1, 10 do
  local composite = {}
  for i = 1, 1000000 do composite[i] = false end
  count = 0
  for i = 2, 999999 do
    if not composite[i + 1] then
      count = count + 1
      for j = i * 2, 999999, i do composite[j + 1] = true end
    end
  end
end
print(count)
