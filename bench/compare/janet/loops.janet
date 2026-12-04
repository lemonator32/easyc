# Integer arithmetic, comparisons and branches in nested loops (bench/loops.ec).
# The code is in a function so its variables are locals, not globals.
(defn run []
  (var sum 0)
  (for i 0 3000
    (for j 0 3000
      (if (= 0 (% (bxor i j) 3))
        (+= sum (- i j))
        (++ sum))))
  (print sum))

(run)
