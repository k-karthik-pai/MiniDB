-- Run on the supplied 100,000-row database. Odd IDs are absent.
.mode scan
SELECT * FROM students WHERE id = 99999;
.stats
.mode index
SELECT * FROM students WHERE id = 99999;
.stats
.exit

