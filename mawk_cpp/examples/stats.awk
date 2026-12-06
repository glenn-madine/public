# stats.awk -- summary statistics for one numeric column
#
# Usage:
#   awk -f stats.awk numbers.txt
#   awk -f stats.awk -v col=3 table.txt
#
# Options:
#   col  which field to read (default 1)

BEGIN {
    if (col == "") col = 1
}

{
    v = $col + 0
    n++
    sum += v
    sumsq += v * v
    if (n == 1 || v < lo) lo = v
    if (n == 1 || v > hi) hi = v
}

END {
    if (n == 0) {
        print "stats: no data"
    } else {
        mean = sum / n
        variance = (n > 1) ? (sumsq - n * mean * mean) / (n - 1) : 0
        if (variance < 0) variance = 0     # rounding can push it below zero

        printf "count    %d\n", n
        printf "sum      %g\n", sum
        printf "mean     %g\n", mean
        printf "std dev  %g\n", sqrt(variance)
        printf "minimum  %g\n", lo
        printf "maximum  %g\n", hi
    }
}
