-- The script for the embedding comparison (see lua_host.c).
-- log_line and host_add are native functions the host registers.

function score(name, seconds)
  log_line("scoring " .. name)
  if seconds <= 0 then error("seconds must be positive") end
  return host_add(100, 300 - seconds)
end

function inc(x) return x + 1 end

function sum_native(n)
  local total = 0
  for i = 1, n do total = host_add(total, 1) end
  return total
end
