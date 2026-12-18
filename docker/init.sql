CREATE TABLE items (id INT PRIMARY KEY, payload TEXT NOT NULL);
INSERT INTO items SELECT g, md5(g::text) FROM generate_series(1, 10000) g;
CREATE TABLE counter (id INT PRIMARY KEY, n BIGINT NOT NULL);
INSERT INTO counter VALUES (1, 0);
