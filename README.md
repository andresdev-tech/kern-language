# Kern

A programming language for reading and querying large data files (CSV, cloud sheets, databases). Kern compiles `.krn` source files to native binaries — no Python, SQL, or other runtime needed.

## Quick Start

```bash
# Build kern
make

# Write a program
cat > query.krn << 'EOF'
get data = "ventas.csv"

select producto, cantidad from data
where precio > 1000
limit 10
EOF

# Run it directly
./kern query.krn

# Or compile to a standalone binary
./kern query.krn -o query
./query
```

## Language Reference

### Variables

```krn
var saludo = "Hola Mundo"
var precio_minimo = 500
```

### Loading data

```krn
get ventas = "ventas.csv"
```

### Queries

```krn
select producto, cantidad from ventas
where precio > 1000 AND ciudad = "Bogotá"
limit 15
```

| Keyword | Description |
|---------|-------------|
| `get name = "file.csv"` | Load a CSV data source into a variable |
| `select col1, col2 from name` | Choose columns (or `select *`) |
| `where col op value` | Filter rows (`==`, `!=`, `>`, `<`, `>=`, `<=`) |
| `AND` / `OR` | Combine multiple conditions |
| `limit n` | Return at most n rows |
| `show` | Print current row (inside a for loop) |
| `count` | Print the number of rows processed |
| `print expr` | Print a value or field |

### Control flow

```krn
for i row in ventas {
    if (row.precio > 500) {
        print row.producto
    }
}
```

### Full example

```krn
var saludo = "Hola Mundo"
print saludo

get ventas = "ventas.csv"

// Query style
select producto, cantidad from ventas
where precio > 1000
limit 10

// Imperative style
for i row in ventas {
    if (row.cantidad >= 20) {
        print row.producto
    }
}
```

## Building from Source

Requirements: a C compiler (gcc or clang).

```bash
make
sudo make install   # installs to /usr/local/bin
```

## How It Works

`kern` reads a `.krn` file, parses it into an AST, generates C code, and compiles it into a native binary using the system C compiler. Without `-o`, it compiles and runs in one step. The resulting binary reads data files directly with zero dependencies.

## License

MIT
