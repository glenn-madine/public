       IDENTIFICATION DIVISION.
       PROGRAM-ID. SALESRPT.
      *    REPORT SECTION: the program only supplies the records. Page
      *    headings, group headings, subtotals and page breaks come
      *    from the report description.
       ENVIRONMENT DIVISION.
       INPUT-OUTPUT SECTION.
       FILE-CONTROL.
           SELECT PRINT-FILE ASSIGN TO "SALES.TXT"
               ORGANIZATION IS LINE SEQUENTIAL.
       DATA DIVISION.
       FILE SECTION.
       FD  PRINT-FILE REPORT IS SALES-REPORT.
       WORKING-STORAGE SECTION.
       01  REGION-LIST VALUE "NORTHEAST SOUTH     MIDWEST   ".
           05  REGION-NAME     PIC X(10) OCCURS 3 TIMES.
       01  SALE.
           05  REGION          PIC X(10).
           05  PERSON          PIC X(12).
           05  QTY             PIC 9(4).
           05  PRICE           PIC 9(3)V99.
       01  R                   PIC 9(2).
       01  P                   PIC 9(2).
       01  N                   PIC 9(4).
       REPORT SECTION.
       RD  SALES-REPORT
           CONTROLS ARE FINAL REGION
           PAGE LIMIT IS 30 LINES
           HEADING 1  FIRST DETAIL 5  LAST DETAIL 25  FOOTING 27.
       01  TYPE IS PAGE HEADING.
           05  LINE 1.
               10  COLUMN 1    VALUE "SALES BY REGION".
               10  COLUMN 45   VALUE "PAGE".
               10  COLUMN 50   PIC Z9 SOURCE PAGE-COUNTER.
           05  LINE 3.
               10  COLUMN 1    VALUE "REGION      NAME".
               10  COLUMN 29   VALUE "QTY     PRICE     AMOUNT".
       01  SALE-LINE TYPE IS DETAIL.
           05  LINE PLUS 1.
               10  COLUMN 1    PIC X(10) SOURCE REGION GROUP INDICATE.
               10  COLUMN 13   PIC X(12) SOURCE PERSON.
               10  COLUMN 27   PIC Z,ZZ9 SOURCE QTY.
               10  COLUMN 34   PIC ZZ9.99 SOURCE PRICE.
               10  COLUMN 42   PIC ZZZ,ZZ9.99 SOURCE QTY * PRICE.
               10  COLUMN 53   VALUE "*" PRESENT WHEN QTY > 500.
       01  TYPE IS CONTROL FOOTING REGION NEXT GROUP PLUS 1.
           05  LINE PLUS 1.
               10  COLUMN 13   VALUE "REGION TOTAL".
               10  REGION-QTY  COLUMN 27 PIC Z,ZZ9 SUM QTY.
       01  TYPE IS CONTROL FOOTING FINAL.
           05  LINE PLUS 1.
               10  COLUMN 13   VALUE "GRAND TOTAL".
               10  COLUMN 26   PIC ZZ,ZZ9 SUM REGION-QTY.
       01  TYPE IS PAGE FOOTING.
           05  LINE 29 COLUMN 1 VALUE "* more than 500 pieces".
       PROCEDURE DIVISION.
       MAIN-PARA.
           OPEN OUTPUT PRINT-FILE.
           INITIATE SALES-REPORT.
           PERFORM VARYING R FROM 1 BY 1 UNTIL R > 3
               MOVE REGION-NAME(R) TO REGION
               PERFORM VARYING P FROM 1 BY 1 UNTIL P > 8 + R
                   COMPUTE N = FUNCTION MOD(R * 211 + P * 97, 700)
                   MOVE N TO QTY
                   COMPUTE PRICE = 4.5 + P * 1.25
                   STRING "SALES REP " P DELIMITED BY SIZE INTO PERSON
                   GENERATE SALE-LINE
               END-PERFORM
           END-PERFORM.
           TERMINATE SALES-REPORT.
           CLOSE PRINT-FILE.
           DISPLAY "The report is in SALES.TXT.".
           STOP RUN.
