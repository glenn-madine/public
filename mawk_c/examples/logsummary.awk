# logsummary.awk -- summarise a web server access log
#
# Input: common log format, e.g.
#   10.0.0.7 - - [05/Dec/2026:10:14:02 +0000] "GET /index.html HTTP/1.1" 200 5124
#
# Usage:
#   awk -f logsummary.awk access.log

{
    # The request and the status are inside double quotes, so split on
    # the quote character first and pick the pieces apart afterwards.
    if (split($0, part, "\"") < 3) {
        skipped++
        next
    }

    split(part[2], request, " ")
    method = request[1]
    path = request[2]
    split(part[3], rest, " ")
    status = rest[1]

    if (method == "" || path == "") {
        skipped++
        next
    }

    statusCount[status]++
    methodCount[method]++
    hits[path]++

    requests++
    traffic += rest[2] + 0
}

END {
    printf "%d requests, %d bytes in, %d malformed lines\n", requests, traffic, skipped

    n = asorti(statusCount, codes)
    printf "\nSTATUS  COUNT\n"
    for (i = 1; i <= n; i++)
        printf "%-7s %5d\n", codes[i], statusCount[codes[i]]

    n = asorti(methodCount, methods)
    printf "\nMETHOD  COUNT\n"
    for (i = 1; i <= n; i++)
        printf "%-7s %5d\n", methods[i], methodCount[methods[i]]

    # Top paths: insertion sort by hit count, descending.
    n = asorti(hits, paths)
    for (i = 2; i <= n; i++) {
        p = paths[i]
        for (j = i - 1; j >= 1; j--) {
            other = paths[j]
            if (hits[other] >= hits[p]) break
            paths[j + 1] = other
        }
        paths[j + 1] = p
    }

    printf "\nTOP PATHS\n"
    for (i = 1; i <= n && i <= 5; i++)
        printf "%-30s %5d\n", paths[i], hits[paths[i]]
}
