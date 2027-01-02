       IDENTIFICATION DIVISION.
       PROGRAM-ID. PAYROLL.
      *    Writes a small employee file, sorts it by department and
      *    prints a report with department totals (a control break).
       ENVIRONMENT DIVISION.
       INPUT-OUTPUT SECTION.
       FILE-CONTROL.
           SELECT EMP-FILE  ASSIGN TO "EMP.DAT"
               ORGANIZATION IS LINE SEQUENTIAL.
           SELECT SORT-FILE ASSIGN TO "SORT.TMP".
           SELECT REPORT-FILE ASSIGN TO "PAYROLL.TXT"
               ORGANIZATION IS LINE SEQUENTIAL.
       DATA DIVISION.
       FILE SECTION.
       FD  EMP-FILE.
       01  EMP-REC.
           05  E-DEPT          PIC X(10).
           05  E-NAME          PIC X(16).
           05  E-HOURS         PIC 9(3)V9.
           05  E-RATE          PIC 9(3)V99.
       SD  SORT-FILE.
       01  SORT-REC.
           05  S-DEPT          PIC X(10).
           05  S-NAME          PIC X(16).
           05  S-HOURS         PIC 9(3)V9.
           05  S-RATE          PIC 9(3)V99.
       FD  REPORT-FILE.
       01  REPORT-LINE         PIC X(60).
       WORKING-STORAGE SECTION.
       01  SAMPLE-DATA.
           05  FILLER          PIC X(35) VALUE
               "PACKAGING Ruth Keller     040002850".
           05  FILLER          PIC X(35) VALUE
               "NETWORK   Sam Ortega      045503100".
           05  FILLER          PIC X(35) VALUE
               "PACKAGING Dan Whitfield   038502475".
           05  FILLER          PIC X(35) VALUE
               "HELP DESK Priya Nair      040002200".
           05  FILLER          PIC X(35) VALUE
               "NETWORK   Lou Brandt      040003350".
           05  FILLER          PIC X(35) VALUE
               "HELP DESK Tom Fields      052002150".
       01  SAMPLE-TABLE REDEFINES SAMPLE-DATA.
           05  SAMPLE-ROW      PIC X(35) OCCURS 6 TIMES.
       01  SWITCHES.
           05  EOF-SWITCH      PIC X VALUE "N".
               88  NO-MORE-RECORDS     VALUE "Y".
       01  COUNTERS.
           05  I               PIC 9(2) COMP.
       01  MONEY-FIELDS COMP-3.
           05  OT-HOURS        PIC S9(3)V9.
           05  GROSS           PIC S9(7)V99.
           05  DEPT-TOTAL      PIC S9(7)V99 VALUE 0.
           05  GRAND-TOTAL     PIC S9(7)V99 VALUE 0.
       01  LAST-DEPT           PIC X(10) VALUE SPACES.
       01  DETAIL-LINE.
           05  D-DEPT          PIC X(12).
           05  D-NAME          PIC X(18).
           05  D-HOURS         PIC ZZ9.9.
           05  FILLER          PIC X(3) VALUE SPACES.
           05  D-GROSS         PIC $$$,$$9.99.
       01  TOTAL-LINE.
           05  FILLER          PIC X(12) VALUE SPACES.
           05  T-TEXT          PIC X(26).
           05  T-AMOUNT        PIC $$$,$$9.99.
       PROCEDURE DIVISION.
       MAIN-PARA.
           PERFORM WRITE-SAMPLE-FILE.
           OPEN OUTPUT REPORT-FILE.
           SORT SORT-FILE ON ASCENDING KEY S-DEPT S-NAME
               USING EMP-FILE
               OUTPUT PROCEDURE IS PRINT-REPORT.
           CLOSE REPORT-FILE.
           DISPLAY "(also written to PAYROLL.TXT)".
           STOP RUN.

       WRITE-SAMPLE-FILE.
           OPEN OUTPUT EMP-FILE.
           PERFORM VARYING I FROM 1 BY 1 UNTIL I > 6
               WRITE EMP-REC FROM SAMPLE-ROW(I)
           END-PERFORM.
           CLOSE EMP-FILE.

       PRINT-REPORT.
           MOVE "DEPARTMENT  NAME              HOURS        GROSS"
               TO REPORT-LINE.
           PERFORM PRINT-LINE.
           PERFORM GET-RECORD.
           PERFORM UNTIL NO-MORE-RECORDS
               IF S-DEPT NOT = LAST-DEPT
                   PERFORM DEPARTMENT-BREAK
               END-IF
               PERFORM PRINT-EMPLOYEE
               PERFORM GET-RECORD
           END-PERFORM.
           PERFORM DEPARTMENT-BREAK.
           MOVE "GRAND TOTAL" TO T-TEXT.
           MOVE GRAND-TOTAL TO T-AMOUNT.
           MOVE TOTAL-LINE TO REPORT-LINE.
           PERFORM PRINT-LINE.

       GET-RECORD.
           RETURN SORT-FILE
               AT END SET NO-MORE-RECORDS TO TRUE
           END-RETURN.

       PRINT-EMPLOYEE.
           MOVE S-DEPT TO D-DEPT.
           MOVE S-NAME TO D-NAME.
           MOVE S-HOURS TO D-HOURS.
      *    Time and a half after 40 hours
           IF S-HOURS > 40
               SUBTRACT 40 FROM S-HOURS GIVING OT-HOURS
           ELSE
               MOVE 0 TO OT-HOURS
           END-IF.
           COMPUTE GROSS ROUNDED =
               (S-HOURS + OT-HOURS * 0.5) * S-RATE.
           MOVE GROSS TO D-GROSS.
           ADD GROSS TO DEPT-TOTAL GRAND-TOTAL.
           MOVE DETAIL-LINE TO REPORT-LINE.
           PERFORM PRINT-LINE.

       DEPARTMENT-BREAK.
           IF LAST-DEPT NOT = SPACES
               STRING "Total " LAST-DEPT DELIMITED BY SIZE
                   INTO T-TEXT
               MOVE DEPT-TOTAL TO T-AMOUNT
               MOVE TOTAL-LINE TO REPORT-LINE
               PERFORM PRINT-LINE
           END-IF.
           MOVE 0 TO DEPT-TOTAL.
           MOVE S-DEPT TO LAST-DEPT.

       PRINT-LINE.
           DISPLAY REPORT-LINE.
           WRITE REPORT-LINE.
