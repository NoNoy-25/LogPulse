# LogPulse — Analizador Concurrente de Logs de Servidor Web

Proyecto Final — Sistemas Operativos (Semestre 2026-2)  
Tecnología en Sistematización de Datos — Universidad Distrital Francisco José de Caldas

## Autores
- **Andrés Felipe Noy Moreno**
- **Quedin Alexis Vanegas**

## Compilación
Requiere `g++` con soporte C++17 y `libncurses-dev` en Linux:

```bash
make          # Compila logpulse y loggen sin advertencias
make gen      # Genera data/access.log con 1 000 000 de líneas sintéticas
make run      # Ejecuta logpulse en modo lote con 4 hilos parseadores
make tsan     # Compila versión instrumentada con ThreadSanitizer (-fsanitize=thread)
make clean    # Elimina binarios, objetos, logs generados y reportes CSV
EOF
q
p
EOF
cat << 'FIN_DEL_ARCHIVO' > README.md
# LogPulse — Analizador Concurrente de Logs de Servidor Web

Proyecto Final — Sistemas Operativos (Semestre 2026-2)  
Tecnología en Sistematización de Datos — Universidad Distrital Francisco José de Caldas

## Autores
- **Andrés Felipe Noy Moreno**
- **Quedin Alexis Vanegas**

## Compilación
Requiere `g++` con soporte C++17 y `libncurses-dev` en Linux:

```bash
make          # Compila logpulse y loggen sin advertencias
make gen      # Genera data/access.log con 1 000 000 de líneas sintéticas
make run      # Ejecuta logpulse en modo lote con 4 hilos parseadores
make tsan     # Compila versión instrumentada con ThreadSanitizer (-fsanitize=thread)
make clean    # Elimina binarios, objetos, logs generados y reportes CSV
EOF
q
p
EOF
eorf
EOF
