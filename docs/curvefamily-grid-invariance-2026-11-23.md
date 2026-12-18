# result - the grid does not move the answer, 2026-11-23

Two curve families on the same BD139, six minutes apart: run 84 on an evenly
spaced 17-point V_CE grid, run 85 on the piecewise 21-point grid shown in the
top-level README. Same five V_BE steps, same compliance, same rest.

Captures: [`curvefamily-bd139-record4-2026-11-23.capture.csv`](curvefamily-bd139-record4-2026-11-23.capture.csv)
(run 84) and
[`curvefamily-bd139-knee-record4-2026-11-23.capture.csv`](curvefamily-bd139-knee-record4-2026-11-23.capture.csv)
(run 85).

Beta comes back **129.0 / 132.4 / 137.0 / 140.2 / 143.8**
against run 85's **128.3 / 132.5 / 137.0 / 140.8 / 144.1** — agreement
inside 0.5% on every curve, with no drift between two runs minutes apart.

The `ib_uA span` column agrees too — run 84's curve 4 reads `84.34 .. 91.99`
µA against run 85's `82.72 .. 89.27`. **It did not, until the reduction was
fixed.** `reduce_family.py` used to drop the first point of each curve to
exclude the saturation corner, which is exactly right on an even grid where
one point is in saturation and wrong on a piecewise grid, where nine are:
run 85's curve 4 read `82.18 .. 240.48` µA, the 240 being a saturation base
current reported as though it were an active-region one.

It now excludes by voltage rather than by count, below `--vce-active`
(default 0.4 V, the firmware's own `vce_low`), and says how many rows it
dropped. Checked against all 15 committed family captures: **8 are unchanged
and 7 move**, and the 7 are exactly those with more than one point below the
knee — the piecewise runs, the warped-grid run, the dedicated knee family, and
the 7-curve run whose clamped top curves sag under 0.4 V.
