       IDENTIFICATION DIVISION.
       PROGRAM-ID. ASSETS.
      *    An ISAM file: ASSETS.DAT holds the records, ASSETS.IDX the
      *    index. Look up, change, delete and browse PCs by asset
      *    number or by the alternate key, the site.
       ENVIRONMENT DIVISION.
       INPUT-OUTPUT SECTION.
       FILE-CONTROL.
           SELECT PC-FILE ASSIGN TO "ASSETS"
               ORGANIZATION IS INDEXED
               ACCESS MODE IS DYNAMIC
               RECORD KEY IS PC-ASSET
               ALTERNATE RECORD KEY IS PC-SITE WITH DUPLICATES
               FILE STATUS IS FILE-STAT.
       DATA DIVISION.
       FILE SECTION.
       FD  PC-FILE.
       COPY "PCREC.CPY".
       WORKING-STORAGE SECTION.
       01  FILE-STAT           PIC XX.
       01  CHOICE              PIC X VALUE SPACE.
       01  SITE-WANTED         PIC X(9).
       01  N                   PIC 9(3) COMP.
       01  SITE-NAMES VALUE "MELBOURNEPALM BAY ORLANDO  ".
           05  SITE-NAME       PIC X(9) OCCURS 3 TIMES.
       PROCEDURE DIVISION.
       MAIN-PARA.
           OPEN I-O PC-FILE.
           IF FILE-STAT = "35"
               PERFORM CREATE-FILE
               OPEN I-O PC-FILE
           END-IF.
           PERFORM UNTIL CHOICE = "Q"
               DISPLAY " "
               DISPLAY "L list  S by site  F find  C change user  "
                   "D delete  Q quit: " WITH NO ADVANCING
               MOVE "Q" TO CHOICE
               ACCEPT CHOICE
               MOVE FUNCTION UPPER-CASE(CHOICE) TO CHOICE
               EVALUATE CHOICE
                   WHEN "L" PERFORM LIST-ALL
                   WHEN "S" PERFORM LIST-SITE
                   WHEN "F" PERFORM FIND-PC
                   WHEN "C" PERFORM CHANGE-USER
                   WHEN "D" PERFORM DELETE-PC
                   WHEN "Q" CONTINUE
                   WHEN OTHER DISPLAY "Please type L, S, F, C, D or Q"
               END-EVALUATE
           END-PERFORM.
           CLOSE PC-FILE.
           STOP RUN.

       CREATE-FILE.
           OPEN OUTPUT PC-FILE.
           PERFORM VARYING N FROM 1 BY 1 UNTIL N > 12
               COMPUTE PC-ASSET = 10000 + FUNCTION MOD(N * 7, 12) * 5
               MOVE SITE-NAME(FUNCTION MOD(N, 3) + 1) TO PC-SITE
               MOVE "unassigned" TO PC-USER
               WRITE PC-REC
           END-PERFORM.
           CLOSE PC-FILE.
           DISPLAY "ASSETS.DAT created with 12 PCs.".

       LIST-ALL.
           MOVE 0 TO PC-ASSET.
           START PC-FILE KEY IS NOT LESS THAN PC-ASSET
               INVALID KEY DISPLAY "The file is empty."
           END-START.
           PERFORM UNTIL FILE-STAT NOT = "00" AND NOT = "02"
               READ PC-FILE NEXT RECORD
                   AT END CONTINUE
                   NOT AT END PERFORM SHOW-PC
               END-READ
           END-PERFORM.

       LIST-SITE.
           DISPLAY "Site: " WITH NO ADVANCING.
           MOVE SPACES TO PC-SITE.
           ACCEPT PC-SITE.
           MOVE FUNCTION UPPER-CASE(PC-SITE) TO PC-SITE SITE-WANTED.
           START PC-FILE KEY IS EQUAL TO PC-SITE
               INVALID KEY DISPLAY "No PCs at that site."
           END-START.
           PERFORM UNTIL FILE-STAT NOT = "00" AND NOT = "02"
               READ PC-FILE NEXT RECORD
                   AT END CONTINUE
                   NOT AT END
                       IF PC-SITE = SITE-WANTED
                           PERFORM SHOW-PC
                       ELSE
                           MOVE "10" TO FILE-STAT
                       END-IF
               END-READ
           END-PERFORM.

       FIND-PC.
           PERFORM ASK-ASSET.
           READ PC-FILE
               INVALID KEY DISPLAY "Not found."
               NOT INVALID KEY PERFORM SHOW-PC
           END-READ.

       CHANGE-USER.
           PERFORM ASK-ASSET.
           READ PC-FILE
               INVALID KEY DISPLAY "Not found."
               NOT INVALID KEY
                   DISPLAY "New user: " WITH NO ADVANCING
                   ACCEPT PC-USER
                   REWRITE PC-REC
                   PERFORM SHOW-PC
           END-READ.

       DELETE-PC.
           PERFORM ASK-ASSET.
           DELETE PC-FILE RECORD
               INVALID KEY DISPLAY "Not found."
               NOT INVALID KEY DISPLAY "Deleted."
           END-DELETE.

       ASK-ASSET.
           DISPLAY "Asset number: " WITH NO ADVANCING.
           ACCEPT PC-ASSET.

       SHOW-PC.
           DISPLAY PC-ASSET "  " PC-SITE "  " PC-USER.
