       IDENTIFICATION DIVISION.
       PROGRAM-ID. PAYMENT.
      *    Works out the monthly payment of a loan.
       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01  R                   PIC 9V9(12) COMP-3.
       LINKAGE SECTION.
       01  TERMS.
           05  L-AMOUNT        PIC 9(7)V99.
           05  L-RATE          PIC 99V999.
           05  L-MONTHS        PIC 9(3).
       01  L-PAYMENT           PIC 9(5)V99.
       PROCEDURE DIVISION USING TERMS L-PAYMENT.
       MAIN-PARA.
           COMPUTE R = L-RATE / 1200.
           COMPUTE L-PAYMENT ROUNDED =
               L-AMOUNT * R / (1 - (1 + R) ** (0 - L-MONTHS))
               ON SIZE ERROR MOVE 0 TO L-PAYMENT
           END-COMPUTE.
           GOBACK.
