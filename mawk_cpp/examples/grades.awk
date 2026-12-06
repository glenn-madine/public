# grades.awk -- average score per student, highest average first
#
# Input: comma separated records of student,score
#
# Usage:
#   awk -F, -f grades.awk scores.csv

NF < 2 { next }

{
    total[$1] += $2
    tests[$1]++
}

END {
    n = 0
    for (name in total)
        names[++n] = name
    asort(names)                       # in place: alphabetical

    # asort() cannot order one array by another array's values, so rank
    # the names by average with a small insertion sort.
    for (i = 2; i <= n; i++) {
        name = names[i]
        avg = total[name] / tests[name]
        for (j = i - 1; j >= 1; j--) {
            other = names[j]
            if (total[other] / tests[other] >= avg) break
            names[j + 1] = other
        }
        names[j + 1] = name
    }

    printf "%-12s %6s %8s\n", "STUDENT", "TESTS", "AVERAGE"
    for (i = 1; i <= n; i++) {
        name = names[i]
        printf "%-12s %6d %8.2f\n", name, tests[name], total[name] / tests[name]
    }
}
