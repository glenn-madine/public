       IDENTIFICATION DIVISION.
       PROGRAM-ID. ENTRYFRM.
      *    SCREEN SECTION: a form in color that saves install requests.
      *    Tab and the arrow keys move, Enter saves, Esc or F3 quits.
       ENVIRONMENT DIVISION.
       CONFIGURATION SECTION.
       SPECIAL-NAMES.
           CRT STATUS IS KEY-PRESSED.
       INPUT-OUTPUT SECTION.
       FILE-CONTROL.
           SELECT REQUEST-FILE ASSIGN TO "REQUESTS.TXT"
               ORGANIZATION IS LINE SEQUENTIAL.
       DATA DIVISION.
       FILE SECTION.
       FD  REQUEST-FILE.
       01  REQUEST-LINE        PIC X(60).
       WORKING-STORAGE SECTION.
       01  KEY-PRESSED         PIC 9(4) VALUE 0.
           88  QUIT-KEY        VALUE 2005 1003.
       01  REQUEST.
           05  PC-NAME         PIC X(15).
           05  PRODUCT         PIC X(25).
           05  COPIES          PIC 9(3).
           05  COST            PIC 9(5)V99.
       01  SAVED               PIC 9(3) VALUE 0.
       01  MESSAGE-TEXT        PIC X(50) VALUE SPACES.
       SCREEN SECTION.
       01  REQUEST-SCREEN BACKGROUND-COLOR 1 FOREGROUND-COLOR 7.
           05  BLANK SCREEN.
           05  LINE 2 COLUMN 20 VALUE " SOFTWARE REQUEST "
               REVERSE-VIDEO.
           05  LINE 5 COLUMN 5  VALUE "PC name:".
           05  COLUMN 20 PIC X(15) USING PC-NAME
               UPPER REQUIRED FOREGROUND-COLOR 6 HIGHLIGHT.
           05  LINE 7 COLUMN 5  VALUE "Product:".
           05  COLUMN 20 PIC X(25) USING PRODUCT
               REQUIRED FOREGROUND-COLOR 6 HIGHLIGHT.
           05  LINE 9 COLUMN 5  VALUE "Copies:".
           05  COLUMN 20 PIC ZZ9 USING COPIES
               FOREGROUND-COLOR 6 HIGHLIGHT.
           05  LINE 11 COLUMN 5 VALUE "Cost each:".
           05  COLUMN 20 PIC ZZ,ZZ9.99 USING COST
               FOREGROUND-COLOR 6 HIGHLIGHT.
           05  LINE 15 COLUMN 5 PIC X(50) FROM MESSAGE-TEXT
               FOREGROUND-COLOR 2 HIGHLIGHT.
           05  LINE 20 COLUMN 5
               VALUE "Enter = save    Esc or F3 = quit" LOWLIGHT.
       PROCEDURE DIVISION.
       MAIN-PARA.
           OPEN OUTPUT REQUEST-FILE.
           PERFORM UNTIL QUIT-KEY
               MOVE SPACES TO PC-NAME PRODUCT
               MOVE 1 TO COPIES
               MOVE 0 TO COST
               DISPLAY REQUEST-SCREEN
               ACCEPT REQUEST-SCREEN
                   NOT ON EXCEPTION PERFORM SAVE-REQUEST
               END-ACCEPT
           END-PERFORM.
           CLOSE REQUEST-FILE.
           STOP RUN.
       SAVE-REQUEST.
           ADD 1 TO SAVED.
           MOVE REQUEST TO REQUEST-LINE.
           WRITE REQUEST-LINE.
           MOVE SPACES TO MESSAGE-TEXT.
           STRING "Saved number " SAVED ": " PC-NAME
               DELIMITED BY SIZE INTO MESSAGE-TEXT.
