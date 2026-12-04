# Function calls through a value and swaps: quicksort with a comparator (bench/sort.ec).
(defn ascending [a b] (- a b))

(defn quicksort [xs lo0 hi0 cmp]
  (var lo lo0)
  (var hi hi0)
  (while (< lo hi)
    (def pivot (in xs (math/floor (/ (+ lo hi) 2))))
    (var i lo)
    (var j hi)
    (while (<= i j)
      (while (< (cmp (in xs i) pivot) 0) (++ i))
      (while (> (cmp (in xs j) pivot) 0) (-- j))
      (when (<= i j)
        (def t (in xs i))
        (put xs i (in xs j))
        (put xs j t)
        (++ i)
        (-- j)))
    (if (< (- j lo) (- hi i))
      (do (quicksort xs lo j cmp) (set lo i))
      (do (quicksort xs i hi cmp) (set hi j)))))

(defn run []
  # Janet numbers are doubles, so the 32-bit multiply of the random number
  # generator is split in two to stay exact.
  (def a-high (math/floor (/ 1103515245 65536)))
  (def a-low (% 1103515245 65536))
  (def xs @[])
  (var seed 12345)
  (repeat 300000
    (def product (+ (* (% (* seed a-high) 65536) 65536) (* seed a-low)))
    (set seed (% (+ product 12345) 4294967296))
    (array/push xs (% (math/floor (/ seed 256)) 1000000)))
  (quicksort xs 0 (- (length xs) 1) ascending)
  (for i 1 (length xs)
    (assert (<= (in xs (- i 1)) (in xs i)) "sorted"))
  (printf "%d %d %d" (in xs 0) (in xs 150000) (in xs 299999)))

(run)
