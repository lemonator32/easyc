# Floating point and record fields: a small n-body simulation (bench/nbody.ec).
(defn advance [bodies dt]
  (def n (length bodies))
  (for i 0 n
    (def bi (in bodies i))
    (for j (+ i 1) n
      (def bj (in bodies j))
      (def dx (- (bi :x) (bj :x)))
      (def dy (- (bi :y) (bj :y)))
      (def dz (- (bi :z) (bj :z)))
      (def d2 (+ (* dx dx) (* dy dy) (* dz dz)))
      (def mag (/ dt (* d2 (math/sqrt d2))))
      (put bi :vx (- (bi :vx) (* dx (bj :mass) mag)))
      (put bi :vy (- (bi :vy) (* dy (bj :mass) mag)))
      (put bi :vz (- (bi :vz) (* dz (bj :mass) mag)))
      (put bj :vx (+ (bj :vx) (* dx (bi :mass) mag)))
      (put bj :vy (+ (bj :vy) (* dy (bi :mass) mag)))
      (put bj :vz (+ (bj :vz) (* dz (bi :mass) mag)))))
  (each b bodies
    (put b :x (+ (b :x) (* dt (b :vx))))
    (put b :y (+ (b :y) (* dt (b :vy))))
    (put b :z (+ (b :z) (* dt (b :vz))))))

(defn energy [bodies]
  (var e 0)
  (def n (length bodies))
  (for i 0 n
    (def b (in bodies i))
    (+= e (* 0.5 (b :mass) (+ (* (b :vx) (b :vx)) (* (b :vy) (b :vy)) (* (b :vz) (b :vz)))))
    (for j (+ i 1) n
      (def bj (in bodies j))
      (def dx (- (b :x) (bj :x)))
      (def dy (- (b :y) (bj :y)))
      (def dz (- (b :z) (bj :z)))
      (-= e (/ (* (b :mass) (bj :mass)) (math/sqrt (+ (* dx dx) (* dy dy) (* dz dz)))))))
  e)

(defn run []
  # A heavy star with four light planets on circular orbits (G = 1).
  (def bodies @[@{:x 0 :y 0 :z 0 :vx 0 :vy 0 :vz 0 :mass 100}])
  (for i 1 5
    (def r (* 5 i))
    (array/push bodies @{:x r :y 0 :z 0 :vx 0 :vy (math/sqrt (/ 100 r))
                         :vz (* 0.01 i) :mass (* 0.001 i)}))
  (printf "%.9f" (energy bodies))
  (repeat 200000 (advance bodies 0.001))
  (printf "%.9f" (energy bodies)))

(run)
