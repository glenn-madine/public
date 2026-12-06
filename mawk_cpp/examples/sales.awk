# sales.awk -- per-region totals from a comma separated sales file
#
# Input: region,rep,units,unit_price
#        The first line may be a column header (use -v header=1).
#
# Usage:
#   awk -F, -v header=1 -f sales.awk sales.csv
#
# Options:
#   header  1 when the first line is a column header

BEGIN {
    if (header == "") header = 0
}

header && NR == 1 { next }
NF < 4            { next }

{
    region = $1
    amount = ($3 + 0) * ($4 + 0)

    if (!(region in seen)) {
        seen[region] = 1
        regions[++nregions] = region
    }

    rows[region]++
    units[region] += $3
    revenue[region] += amount

    totalUnits += $3
    totalRevenue += amount
    totalRows++
}

END {
    asort(regions)                          # in place: alphabetical

    printf "%-10s %6s %10s %14s\n", "REGION", "ROWS", "UNITS", "REVENUE"
    printf "%-10s %6s %10s %14s\n", "------", "----", "-----", "-------"

    for (i = 1; i <= nregions; i++) {
        r = regions[i]
        printf "%-10s %6d %10d %14.2f\n", r, rows[r], units[r], revenue[r]
    }

    printf "%-10s %6d %10d %14.2f\n", "TOTAL", totalRows, totalUnits, totalRevenue
    printf "average order value: %.2f\n", totalRevenue / totalRows
}
