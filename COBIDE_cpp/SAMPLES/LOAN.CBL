       IDENTIFICATION DIVISION.
       PROGRAM-ID. LOAN.
      *    A loan table. CALLs the separate program PAYMENT, which
      *    COB64 finds in PAYMENT.CBL and compiles in.
       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01  LOAN-TERMS.
           05  PRINCIPAL       PIC 9(7)V99 VALUE 18500.
           05  YEARLY-RATE     PIC 99V999  VALUE 6.25.
           05  MONTHS          PIC 9(3)    VALUE 48.
       01  MONTHLY             PIC 9(5)V99.
       01  INTEREST            PIC 9(5)V99.
       01  PAID-INTEREST       PIC 9(7)V99 VALUE 0.
       01  M                   PIC 9(3).
       01  E-LINE.
           05  E-MONTH         PIC ZZ9.
           05  E-PAY           PIC ZZZ,ZZ9.99.
           05  E-INT           PIC ZZZ,ZZ9.99.
           05  E-LEFT          PIC Z,ZZZ,ZZ9.99.
       PROCEDURE DIVISION.
       MAIN-PARA.
           CALL "PAYMENT" USING LOAN-TERMS MONTHLY.
           DISPLAY "Month   Payment  Interest     Balance".
           PERFORM VARYING M FROM 1 BY 1 UNTIL M > MONTHS
               COMPUTE INTEREST ROUNDED =
                   PRINCIPAL * YEARLY-RATE / 1200
               ADD INTEREST TO PAID-INTEREST PRINCIPAL
               IF M = MONTHS OR MONTHLY > PRINCIPAL
                   MOVE PRINCIPAL TO MONTHLY
               END-IF
               SUBTRACT MONTHLY FROM PRINCIPAL
               IF FUNCTION MOD(M, 12) = 0 OR M = 1
                   MOVE M TO E-MONTH
                   MOVE MONTHLY TO E-PAY
                   MOVE INTEREST TO E-INT
                   MOVE PRINCIPAL TO E-LEFT
                   DISPLAY E-LINE
               END-IF
           END-PERFORM.
           MOVE PAID-INTEREST TO E-LEFT.
           DISPLAY "Total interest: " E-LEFT.
           STOP RUN.
