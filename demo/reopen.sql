SELECT * FROM students WHERE id = 76;
.stats
SELECT * FROM students ORDER BY id;
.mode scan
SELECT * FROM students WHERE id = 999999;
.stats
.mode index
SELECT * FROM students WHERE id = 999999;
.stats
.exit

