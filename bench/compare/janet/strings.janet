# Strings and the collector: building, concatenating and comparing (bench/strings.ec).
# A buffer is Janet's string builder.
(defn run []
  (def sb @"")
  (var matches 0)
  (for i 0 1000000
    (def s (string "item-" (% i 1000)))
    (when (= s "item-500") (++ matches))
    (buffer/push-string sb s)
    (when (> (length sb) 10000) (buffer/clear sb)))
  (printf "%d %d" matches (length sb)))

(run)
