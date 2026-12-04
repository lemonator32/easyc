-- Calls and returns: naive recursive Fibonacci (bench/fib.ec).
local function fib(n)
  if n < 2 then return n end
  return fib(n - 1) + fib(n - 2)
end

print(fib(32))
