# Safety

A source config usually comes from somewhere else, such as a workflow file. fbmq treats it as untrusted: nothing in it may change the database or run more than the one read. SQL Server is the exception: there the login must be read-only ([below](#sql-server)).

## Names are quoted

Table and column names are never pasted into SQL as they are (`src/engine/sql.cc`).
Each name is put in double quotes, and a double quote inside it is doubled: `we"ird` becomes `"we""ird"`.
MySQL quotes with backticks and SQL Server with brackets, the same way: the closing quote inside a name is doubled (`DialectFor`).
A dot splits a schema from a table, and each part is quoted on its own.
An empty name or a name with a NUL byte is refused.
So the table name `x; DROP TABLE t; --` reads the table of that name, and fails if there is none.

SQLite reads a double-quoted name that matches no column as a string constant. fbmq turns that off (`SQLITE_DBCONFIG_DQS_DML` and `_DDL`), so a misspelled column is an error, not a column of constant text.

## The cursor is a parameter

The cursor value is bound as a parameter (`?1`, `$1` or `?`), never written into the SQL, whatever its text.

## Queries

A query must start with `SELECT` or `WITH` after any comments; anything else is refused by `Session::Create`.
The database then checks the rest. The SQLite driver (`src/drivers/sqlite.cc`):

- opens the file with `SQLITE_OPEN_READONLY`, so no write reaches the file;
- sets `PRAGMA query_only = 1`, defensive mode (`SQLITE_DBCONFIG_DEFENSIVE`), and turns off loading extensions;
- prepares one statement and refuses the read when anything but spaces and comments follows it, so `SELECT 1; DELETE FROM t` is refused;
- refuses a statement that SQLite says can write (`sqlite3_stmt_readonly`), such as `WITH d AS (DELETE ... RETURNING *) SELECT ...`.

Wrapping a query in `SELECT * FROM (<query>\n) AS fbmq_q` does not let a query close the parenthesis and add a statement: the result is still checked as one read-only statement.

`tests/safety_test.cc` checks each of these, and that the database file is unchanged byte for byte afterwards.

## PostgreSQL

The PostgreSQL driver (`src/drivers/postgres.cc`):

- sets `default_transaction_read_only` and runs the read inside `BEGIN TRANSACTION READ ONLY`. The server then refuses every write: `INSERT`, `UPDATE`, `DELETE` (also inside `WITH`), `nextval()`, `SELECT ... FOR UPDATE`, and turning read-only off again;
- sends the statement with the extended query protocol, which accepts exactly one statement, so `SELECT 1; DELETE FROM t` is refused;
- binds the cursor as a parameter.

A read-only transaction still lets a query call functions that act outside the data, such as `pg_sleep` or `pg_terminate_backend` on the same user's sessions.
Connect with a role that may only read the tables it needs.

`tests/postgres_test.cc` checks each refusal, and that the table and a sequence are unchanged afterwards.

## DuckDB

The DuckDB driver opens the file read-only, turns external access off (no `read_csv`, `read_parquet`, `ATTACH` or `COPY` of other files or URLs), turns automatic extension loading off, and locks the configuration so no `SET` turns these back on.
DuckDB splits the text itself, and the read must be exactly one statement of type SELECT ([duckdb.md](duckdb.md)).

## MySQL and MariaDB

The MySQL driver runs the read inside `START TRANSACTION READ ONLY`, after `SET SESSION TRANSACTION READ ONLY`: the server refuses `INSERT`, `UPDATE`, `DELETE`, `CREATE` and `SELECT ... FOR UPDATE`.
The statement is a server-side prepared statement, which holds exactly one statement.
The connection takes only known settings: none can run SQL when connecting, load a plugin or read an option file, and `LOAD DATA LOCAL` is off ([mysql.md](mysql.md)).

## SQL Server

**The SQL Server driver does not keep a query from writing.** SQL Server has no read-only transaction, and a request may hold several statements. Use a login that may only read.
The rollback at the end of a read is no protection, since a query can send its own `COMMIT`. Table reads are safe: fbmq writes their `SELECT` itself ([sqlserver.md](sqlserver.md)).

`tests/drivers_test.cc` checks the DuckDB, MySQL, MariaDB and SQL Server refusals, and that the data is unchanged afterwards.
