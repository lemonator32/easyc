# Maps: integer keys and string keys, with Janet tables (bench/maps.ec).
(defn run []
  (def sq @{})
  (for i 0 200000 (put sq (* i 7) i))
  (var sum 0)
  (repeat 20
    (for i 0 200000 (+= sum (in sq (* i 7)))))
  (loop [i :range [0 200000 4]] (put sq (* i 7) (+ 1 (in sq (* i 7)))))
  (loop [i :range [0 200000 2]] (put sq (* i 7) nil))
  (eachp [k v] sq (+= sum v))
  (print (length sq) " " sum)

  (def words @[])
  (for i 0 1000 (array/push words (string "word" i)))
  (def counts @{})
  (for i 0 1500000
    (def w (in words (% (+ (* i 31) (math/floor (/ i 1000))) 1000)))
    (put counts w (+ 1 (get counts w 0))))
  (var weighted 0)
  (eachp [w c] counts (+= weighted (* c (length w))))
  (print (length counts) " " weighted))

(run)
