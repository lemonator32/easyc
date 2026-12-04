# Calls and returns: naive recursive Fibonacci (bench/fib.ec).
(defn fib [n]
  (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2)))))

(print (fib 32))
