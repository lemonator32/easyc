-- Strings and the collector: building, concatenating and comparing (bench/strings.ec).
-- A table of parts is Lua's string builder (joined with table.concat); the
-- length is kept alongside, as sb_len reports it.
local parts, nparts, len = {}, 0, 0
local matches = 0
for i = 0, 999999 do
  local s = "item-" .. tostring(i % 1000)
  if s == "item-500" then matches = matches + 1 end
  nparts = nparts + 1
  parts[nparts] = s
  len = len + #s
  if len > 10000 then parts, nparts, len = {}, 0, 0 end
end
print(string.format("%d %d", matches, len))
