# Array indexing: the sieve of Eratosthenes, repeated (bench/sieve.ec).
(defn run []
  (var count 0)
  (repeat 10
    (def composite @[])
    (for i 0 1000000 (array/push composite false))
    (set count 0)
    (for i 2 1000000
      (unless (in composite i)
        (++ count)
        (loop [j :range [(* i 2) 1000000 i]]
          (put composite j true)))))
  (print count))

(run)
