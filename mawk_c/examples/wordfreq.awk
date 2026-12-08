# wordfreq.awk -- count words and print the most frequent ones
#
# Usage:
#   awk -f wordfreq.awk [file ...]
#   awk -f wordfreq.awk -v top=5 file
#
# Options:
#   top  how many words to report (default 10)

BEGIN {
    if (top == "") top = 10
}

{
    # Fold case, then split on anything that is not a letter, digit,
    # apostrophe, underscore or hyphen.
    gsub(/[^A-Za-z0-9'_-]+/, " ")
    n = split(tolower($0), word, " ")

    for (i = 1; i <= n; i++) {
        w = word[i]
        if (w == "") continue
        count[w]++
    }
}

END {
    # asorti() copies the indices of count[] (the words) to sorted[].
    n = asorti(count, sorted)

    # Insertion sort by count, descending, then alphabetically so the
    # report is stable no matter what order the array was walked in.
    for (i = 2; i <= n; i++) {
        w = sorted[i]
        for (j = i - 1; j >= 1; j--) {
            other = sorted[j]
            if (count[other] > count[w]) break
            if (count[other] == count[w] && other < w) break
            sorted[j + 1] = other
        }
        sorted[j + 1] = w
    }

    printf "%-20s %s\n", "WORD", "COUNT"
    printf "%-20s %s\n", "----", "-----"
    for (i = 1; i <= n && i <= top; i++)
        printf "%-20s %d\n", sorted[i], count[sorted[i]]
}
