# The MySQL and MariaDB driver

`driver = "mysql"` reads from MySQL and MariaDB through MariaDB Connector/C (`src/drivers/mysql.cc`). It is tested with MySQL 8.4 and MariaDB 11.
Build it with `FBMQ_WITH_MYSQL` (on by default); it needs MariaDB Connector/C (`brew install mariadb-connector-c`, `apt install libmariadb-dev`).

```cpp
fbmq::SourceSpec src{
    .driver = "mysql",
    .connection = "host=db.example port=3306 user=reader password=... database=shop",
    .table = "orders",
    .time_column = "created_at",
    .cursor_column = "id",
};
```

## Connection

`connection` is `key=value` settings separated by spaces. A value in single quotes may hold spaces; `\'` and `\\` stand for a quote and a backslash.

| Key | Meaning |
|---|---|
| `host` | Required. A host name or address. |
| `port` | Default 3306. |
| `user`, `password`, `database` | The login and the database. |
| `ssl-mode` | `preferred` (the default), `required` (TLS, any certificate) or `verify-identity` (TLS, a certificate for `host`). |
| `ssl-ca` | A CA file for `verify-identity`. |
| `connect-timeout` | Seconds, default 15. |

Any other key is refused, so a config cannot run SQL when connecting (`init-command`), load a plugin (`plugin-dir`, `default-auth`) or read an option file. fbmq turns `LOAD DATA LOCAL` off, so a server cannot ask for a file of this machine.

Every read opens its own connection and runs:

| Statement | Why |
|---|---|
| `SET SESSION time_zone = '+00:00'` | `TIMESTAMP` values arrive in UTC. |
| `SET SESSION TRANSACTION READ ONLY`, then `START TRANSACTION READ ONLY` | Nothing can write ([safety.md](safety.md#mysql-and-mariadb)). |

## Names

Names are quoted with backticks, since MySQL reads a double-quoted word as a string unless `ANSI_QUOTES` is on. `shop.orders` reads that database's table.

## Statements

The statement is a server-side prepared statement, which holds exactly one statement. A query may not hold `?` placeholders.
Rows are fetched unbuffered, so memory stays bounded however large the result. A stop cuts the connection at once instead of reading the rest.

## Types

| MySQL type | Kind | Attribute |
|---|---|---|
| `TINYINT` ... `BIGINT`, `YEAR` | integer | `42` (`TINYINT(1)` too) |
| `BIGINT UNSIGNED` | integer, or real above the int64 range | exact |
| `FLOAT`, `DOUBLE` | real | the shortest exact form, `0.1` |
| `DECIMAL` | real | exact, with its scale |
| `BLOB`, `BINARY`, `VARBINARY`, `BIT` | blob | hex |
| `DATETIME`, `TIMESTAMP`, `DATE`, `TIME` | text | `2026-11-29 10:00:01.123456` |
| everything else (`VARCHAR`, `TEXT`, `ENUM`, `SET`, `JSON`) | text | the text |

`DATETIME` has no zone: it is read in `time_offset_minutes`. `TIMESTAMP` arrives in UTC.
