#!/bin/bash
echo "=== INFORMACION DE CPU ==="
lscpu | grep -E "Model name|CPU\(s\)|Thread|Core"
echo ""

echo "=== 1. ESCALABILIDAD DE HILOS (1, 2, 4, 8 parseadores con mmap) ==="
for T in 1 2 4 8; do
    ./logpulse -m lote -t $T --batch-exit data/access.log
done

echo ""
echo "=== 2. COMPARATIVA mmap() vs read() (-t 4) ==="
./logpulse -m lote -t 4 --batch-exit data/access.log
./logpulse -m lote -t 4 --read --batch-exit data/access.log
