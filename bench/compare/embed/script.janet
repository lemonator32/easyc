# The script for the embedding comparison (see janet_host.c).
# log-line and host-add are native functions the host registers.

(defn score [name seconds]
  (log-line (string "scoring " name))
  (when (<= seconds 0) (error "seconds must be positive"))
  (host-add 100 (- 300 seconds)))

(defn inc [x] (+ x 1))

(defn sum-native [n]
  (var total 0)
  (for i 0 n (set total (host-add total 1)))
  total)
