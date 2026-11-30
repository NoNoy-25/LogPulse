import matplotlib.pyplot as plt

hilos, rps_hilos, tiempos_hilos = [], [], []
metodos, tiempos_io, minflt_io, rss_io = [], [], [], []

with open("resultados_experimentos.txt", "r") as f:
    for line in f:
        if line.startswith("RESULTADO|"):
            parts = dict(item.split("=") for item in line.strip().split("|")[1:])
            t = int(parts["hilos"])
            m = parts["metodo"]
            tiempo = float(parts["tiempo_s"])
            rps = float(parts["rps"])
            minflt = int(parts["minflt"])
            rss = int(parts["rss_kb"]) / 1024.0

            if len(hilos) < 4 and m == "mmap":
                hilos.append(t)
                rps_hilos.append(rps)
                tiempos_hilos.append(tiempo)
            elif len(hilos) == 4:
                metodos.append(f"{m}()")
                tiempos_io.append(tiempo)
                minflt_io.append(minflt)
                rss_io.append(rss)

fig, ax1 = plt.subplots(figsize=(7, 4.2))
bars = ax1.bar([str(h) for h in hilos], rps_hilos, color=["#4A90E2", "#357ABD", "#2B5B84", "#1F4260"], width=0.5)
ax1.set_title("Rendimiento de LogPulse según número de hilos parseadores (1M líneas)")
ax1.set_xlabel("Número de hilos parseadores (-t)")
ax1.set_ylabel("Rendimiento (líneas / segundo)")
ax1.grid(axis="y", linestyle="--", alpha=0.5)
for bar, val in zip(bars, rps_hilos):
    ax1.text(bar.get_x() + bar.get_width()/2, val + max(rps_hilos)*0.015, f"{val:,.0f}", ha="center", fontsize=9)
plt.tight_layout()
plt.savefig("grafica_escalabilidad_hilos.png", dpi=200)
plt.close()

fig, axes = plt.subplots(1, 3, figsize=(10, 3.8))
axes[0].bar(metodos, tiempos_io, color=["#2E7D32", "#E65100"], width=0.45)
axes[0].set_title("Tiempo total (s)")
axes[0].grid(axis="y", linestyle="--", alpha=0.5)

axes[1].bar(metodos, minflt_io, color=["#2E7D32", "#E65100"], width=0.45)
axes[1].set_title("Fallos de página menores")
axes[1].grid(axis="y", linestyle="--", alpha=0.5)

axes[2].bar(metodos, rss_io, color=["#2E7D32", "#E65100"], width=0.45)
axes[2].set_title("Memoria residente VmRSS (MB)")
axes[2].grid(axis="y", linestyle="--", alpha=0.5)

plt.suptitle("Comparativa de E/S en modo lote: mmap() vs read() (-t 4)")
plt.tight_layout()
plt.savefig("grafica_mmap_vs_read.png", dpi=200)
plt.close()
print("Listo: grafica_escalabilidad_hilos.png y grafica_mmap_vs_read.png")
