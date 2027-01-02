       IDENTIFICATION DIVISION.
       PROGRAM-ID. HELLO.
      *    The smallest useful program: ask for a name and greet it.
       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01  USER-NAME           PIC X(30).
       01  TODAY.
           05  T-YEAR          PIC 9(4).
           05  T-MONTH         PIC 99.
           05  T-DAY           PIC 99.
       PROCEDURE DIVISION.
       MAIN-PARA.
           DISPLAY "What is your name? " WITH NO ADVANCING.
           ACCEPT USER-NAME.
           ACCEPT TODAY FROM DATE YYYYMMDD.
           DISPLAY "Hello, " FUNCTION TRIM(USER-NAME) "! Today is "
               T-MONTH "/" T-DAY "/" T-YEAR ".".
           STOP RUN.
