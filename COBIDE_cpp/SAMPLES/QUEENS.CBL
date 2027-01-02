identification division.
program-id. queens.
*> Free format: the eight queens puzzle, with a table and GO TO-free loops.
data division.
working-storage section.
78 board-size value 8.
01 queen-table.
   05 q pic 99 comp occurs 20 times.
01 r          pic s99 comp.
01 k          pic s99 comp.
01 diff       pic s99 comp.
01 solutions  pic 9(5) value 0.
01 safe-flag  pic x.
   88 safe    value "Y" when set to false is "N".
01 board-row  pic x(40).
procedure division.
main-para.
    move 1 to r  move 0 to q(1)
    perform until r = 0
        add 1 to q(r)
        if q(r) > board-size
            subtract 1 from r
        else
            perform check-row
            if safe
                if r = board-size
                    add 1 to solutions
                    if solutions = 1 perform show-board end-if
                else
                    add 1 to r
                    move 0 to q(r)
                end-if
            end-if
        end-if
    end-perform
    display "Solutions: " solutions
    stop run.

check-row.
    set safe to true
    perform varying k from 1 by 1 until k >= r or not safe
        compute diff = q(r) - q(k)
        if diff < 0 compute diff = 0 - diff end-if
        if diff = 0 or diff = r - k
            set safe to false
        end-if
    end-perform.

show-board.
    perform varying k from 1 by 1 until k > board-size
        move all ". " to board-row
        move spaces to board-row(board-size * 2 + 1:)
        move "Q" to board-row(q(k) * 2 - 1:1)
        display board-row
    end-perform.
