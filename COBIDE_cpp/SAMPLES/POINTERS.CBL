       IDENTIFICATION DIVISION.
       PROGRAM-ID. POINTERS.
      *    POINTER items: a linked list built with ALLOCATE and FREE,
      *    a call through a PROCEDURE-POINTER, and (for old programs)
      *    a GO TO that ALTER changes.
       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01  LIST-HEAD           POINTER VALUE NULL.
       01  THIS-NODE           POINTER.
       01  ROUTINE             PROCEDURE-POINTER.
       01  I                   PIC 9(2).
       01  SUM-OF-SQUARES      PIC 9(5) VALUE 0.
       01  NODE                BASED.
           05  NEXT-NODE       POINTER.
           05  NODE-NUMBER     PIC 9(3).
           05  NODE-SQUARE     PIC 9(5).
       PROCEDURE DIVISION.
       MAIN-PARA.
           PERFORM VARYING I FROM 1 BY 1 UNTIL I > 5
               ALLOCATE NODE
               MOVE I TO NODE-NUMBER
               COMPUTE NODE-SQUARE = I * I
               SET NEXT-NODE TO LIST-HEAD
               SET LIST-HEAD TO ADDRESS OF NODE
           END-PERFORM.
           SET ROUTINE TO ENTRY "ADDUP".
           PERFORM UNTIL LIST-HEAD = NULL
               SET ADDRESS OF NODE TO LIST-HEAD
               DISPLAY NODE-NUMBER " squared is " NODE-SQUARE
               CALL ROUTINE USING NODE-SQUARE SUM-OF-SQUARES
               SET THIS-NODE TO LIST-HEAD
               SET LIST-HEAD TO NEXT-NODE
               FREE THIS-NODE
           END-PERFORM.
           DISPLAY "Together: " SUM-OF-SQUARES.
           PERFORM SWITCH-PARA THRU SWITCH-EXIT 3 TIMES.
           STOP RUN.
       SWITCH-PARA.
           GO TO FIRST-TIME.
       FIRST-TIME.
           DISPLAY "First time through".
           ALTER SWITCH-PARA TO PROCEED TO LATER-TIMES.
           GO TO SWITCH-EXIT.
       LATER-TIMES.
           DISPLAY "ALTER sends us here from now on".
       SWITCH-EXIT.
           EXIT.
       END PROGRAM POINTERS.

       IDENTIFICATION DIVISION.
       PROGRAM-ID. ADDUP.
       DATA DIVISION.
       LINKAGE SECTION.
       01  ONE-VALUE           PIC 9(5).
       01  TOTAL               PIC 9(5).
       PROCEDURE DIVISION USING ONE-VALUE TOTAL.
           ADD ONE-VALUE TO TOTAL.
           GOBACK.
       END PROGRAM ADDUP.
