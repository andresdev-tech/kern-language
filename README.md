# Tint

A programming language for reading and querying large data files (CSV, cloud sheets, databases). Tint compiles `.tint` source files to native binaries — no Python, SQL, or other runtime needed.

## Quick Start

```bash
# Build the compiler
make

# Write a Tint program
cat > query.tint << 'EOF'
LOAD "data.csv"
SELECT name, age
WHERE age > 25
LIMIT 10
SHOW
EOF

# Compile and run
./tintc query.tint -o query
./query
```

## Language Reference

### Keywords

| Keyword | Description |
|---------|-------------|
| `LOAD "file.csv"` | Load a CSV data source |
| `SELECT col1, col2` | Choose columns (or `SELECT *` for all) |
| `WHERE col op value` | Filter rows (`=`, `!=`, `>`, `<`, `>=`, `<=`) |
| `AND` / `OR` | Combine multiple conditions |
| `LIMIT n` | Return at most n rows |
| `SHOW` | Print results to stdout |
| `COUNT` | Print the number of matching rows |

### Example

```tint
LOAD "ventas.csv"
SELECT producto, cantidad, ciudad
WHERE precio > 1000 AND ciudad = "Bogotá"
LIMIT 15
SHOW
```

## Building from Source

Requirements: a C compiler (gcc or clang).

```bash
make
sudo make install   # installs to /usr/local/bin
```

## How It Works

`tintc` reads a `.tint` file, parses it into an AST, generates C code, and compiles it into a native binary using the system C compiler. The resulting binary reads data files directly with zero dependencies.

## License

MIT
