#!/usr/bin/env bash
set -uo pipefail

# E2 compara la politica de escritores en sus dos implementaciones:
#   - cond: mutex y variable(s) de condicion.
#   - atomic: operaciones atomicas y CAS.
# Se utiliza el mismo ejecutable ./rw de E1 y se activa notraza para
# eliminar el costo de registrar eventos durante las mediciones.
#
# El script genera UN SOLO archivo: resultados_e2.txt. Este contiene
# las 50 salidas individuales y, al final, los promedios de cinco
# repeticiones para cada configuracion. No modifica E1.

export LC_ALL=C
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$DIR"

ARCHIVO_SALIDA="resultados_e2.txt"
REPETICIONES=5

CONFIGURACIONES=(
    "1 1 20 500 500"
    "6 2 100 200 500"
    "2 6 100 500 200"
    "8 8 10000 0 0"
    "8 1 200 1000 100"
)

printf 'Compilando el ejecutable comun rw...\n'
if ! make; then
    echo "Error: no se pudo compilar rw. No se ejecutaron las pruebas E2." >&2
    exit 1
fi

# Elimina los dos archivos de la version anterior, si existen, y evita
# mezclar resultados de una ejecucion previa con las mediciones actuales.
rm -f resultados_e2_detallados.txt resumen_e2.txt "$ARCHIVO_SALIDA"

cat > "$ARCHIVO_SALIDA" <<HEADER
======================================================================
TAREA 2 - E2: COSTO DE SINCRONIZACION Y ANALISIS
======================================================================
Comparacion: cond escritores (mutex/condition_variable) vs atomic escritores.
Traza: desactivada mediante notraza.
Repeticiones por modo y configuracion: $REPETICIONES.
Total esperado: 50 ejecuciones.

Configuraciones:
  L=1 E=1 K=20    dur_lec_us=500  dur_esc_us=500
  L=6 E=2 K=100   dur_lec_us=200  dur_esc_us=500
  L=2 E=6 K=100   dur_lec_us=500  dur_esc_us=200
  L=8 E=8 K=10000 dur_lec_us=0    dur_esc_us=0
  L=8 E=1 K=200   dur_lec_us=1000 dur_esc_us=100

Cada bloque RUN contiene los resultados de una ejecucion individual.
Al final se incluyen los promedios de las cinco repeticiones de cada caso.
Los tiempos corresponden al equipo donde se ejecuto este script.
======================================================================
HEADER

TOTAL=0
EXITOSAS=0
FALLIDAS=0

for CONFIG in "${CONFIGURACIONES[@]}"; do
    read -r L E K DUR_LEC DUR_ESC <<< "$CONFIG"

    for MODO in cond atomic; do
        for ((REP=1; REP<=REPETICIONES; REP++)); do
            TOTAL=$((TOTAL + 1))
            {
                echo
                echo "----------------------------------------------------------------------"
                echo "RUN $TOTAL/50 | modo=$MODO | politica=escritores | L=$L E=$E K=$K dur_lec_us=$DUR_LEC dur_esc_us=$DUR_ESC | repeticion=$REP/$REPETICIONES"
                echo "Comando: ./rw $MODO escritores $L $E $K $DUR_LEC $DUR_ESC notraza"
                echo "----------------------------------------------------------------------"
            } >> "$ARCHIVO_SALIDA"

            SALIDA=$(./rw "$MODO" escritores "$L" "$E" "$K" \
                "$DUR_LEC" "$DUR_ESC" notraza 2>&1)
            ESTADO=$?

            {
                printf '%s\n' "$SALIDA"
                echo "exit_status: $ESTADO"
            } >> "$ARCHIVO_SALIDA"

            if [ "$ESTADO" -eq 0 ] && grep -q '^correcto: SI$' <<< "$SALIDA"; then
                EXITOSAS=$((EXITOSAS + 1))
            else
                FALLIDAS=$((FALLIDAS + 1))
            fi
        done
    done
done

# Agrega al mismo archivo la tabla de promedios requerida por E2.
python3 - "$ARCHIVO_SALIDA" "$TOTAL" "$EXITOSAS" "$FALLIDAS" <<'PY'
import re
import sys
from collections import defaultdict
from pathlib import Path

path = Path(sys.argv[1])
total_ejecuciones = int(sys.argv[2])
exitosas_shell = int(sys.argv[3])
fallidas_shell = int(sys.argv[4])
texto = path.read_text(encoding="utf-8", errors="replace")

patron_run = re.compile(
    r"^RUN (\d+)/50 \| modo=(\w+) \| politica=escritores \| "
    r"L=(\d+) E=(\d+) K=(\d+) dur_lec_us=(\d+) dur_esc_us=(\d+) "
    r"\| repeticion=(\d+)/5$",
    re.MULTILINE,
)

campos = {
    "pared": r"^tiempo real \(s\):\s*([0-9.eE+-]+)$",
    "cpu": r"^tiempo CPU \(s\):\s*([0-9.eE+-]+)$",
    "max_lectoras_simultaneas": r"^maximo de lectoras simultaneas:\s*(\d+)$",
    "prom_lectoras": r"^espera promedio lectoras \(us\):\s*([0-9.eE+-]+)$",
    "max_lectoras": r"^espera maxima lectoras \(us\):\s*([0-9.eE+-]+)$",
    "prom_escritoras": r"^espera promedio escritoras \(us\):\s*([0-9.eE+-]+)$",
    "max_escritoras": r"^espera maxima escritoras \(us\):\s*([0-9.eE+-]+)$",
    "fallos_recurso": r"^intentos fallidos por recurso ocupado:\s*(\d+)$",
    "fallos_prioridad": r"^intentos fallidos por escritoras esperando:\s*(\d+)$",
    "fallos_cas": r"^intentos fallidos por CAS:\s*(\d+)$",
}

coincidencias = list(patron_run.finditer(texto))
grupos = defaultdict(list)

for indice, match in enumerate(coincidencias):
    inicio = match.end()
    fin = coincidencias[indice + 1].start() if indice + 1 < len(coincidencias) else len(texto)
    bloque = texto[inicio:fin]

    numero_run = int(match.group(1))
    modo = match.group(2)
    config = tuple(int(x) for x in match.groups()[2:7])
    repeticion = int(match.group(8))

    registro = {"run": numero_run, "repeticion": repeticion}
    for nombre, patron in campos.items():
        encontrado = re.search(patron, bloque, re.MULTILINE)
        if encontrado:
            registro[nombre] = float(encontrado.group(1))

    estado = re.search(r"^exit_status:\s*(\d+)$", bloque, re.MULTILINE)
    correcto = re.search(r"^correcto: SI$", bloque, re.MULTILINE) is not None
    registro["correcto"] = correcto and estado is not None and int(estado.group(1)) == 0
    grupos[(config, modo)].append(registro)

lineas = [
    "",
    "======================================================================",
    "RESUMEN ESTADISTICO E2 - PROMEDIOS DE CINCO EJECUCIONES",
    "======================================================================",
    f"Ejecuciones intentadas: {total_ejecuciones}",
    f"Ejecuciones correctas: {exitosas_shell}",
    f"Ejecuciones fallidas: {fallidas_shell}",
    f"Bloques RUN encontrados en el archivo: {len(coincidencias)}",
    "",
    "Criterio de agregacion:",
    "- Cada promedio corresponde a la media aritmetica de las cinco ejecuciones.",
    "- La espera maxima resumida es la media de los cinco maximos individuales.",
    "- Para lectoras simultaneas se informa la media de los maximos por ejecucion",
    "  y el mayor valor observado entre las cinco repeticiones.",
    "- Los contadores atomicos se promedian entre las cinco ejecuciones.",
    "",
]

configs_orden = [
    (1, 1, 20, 500, 500),
    (6, 2, 100, 200, 500),
    (2, 6, 100, 500, 200),
    (8, 8, 10000, 0, 0),
    (8, 1, 200, 1000, 100),
]

for config in configs_orden:
    L, E, K, dur_lec, dur_esc = config
    lineas.append("-" * 70)
    lineas.append(
        f"CONFIGURACION: L={L} E={E} K={K} "
        f"dur_lec_us={dur_lec} dur_esc_us={dur_esc}"
    )

    for modo in ("cond", "atomic"):
        registros = sorted(grupos.get((config, modo), []), key=lambda r: r["repeticion"])
        correctas = sum(1 for r in registros if r.get("correcto"))
        lineas.append("")
        lineas.append(f"Modo: {modo} escritores")
        lineas.append(f"Ejecuciones registradas: {len(registros)}/5")
        lineas.append(f"Ejecuciones correctas: {correctas}/{len(registros)}")

        def valores(campo):
            return [r[campo] for r in registros if campo in r]

        def media(campo):
            nums = valores(campo)
            return sum(nums) / len(nums) if nums else None

        def formato(campo, decimales=6):
            numero = media(campo)
            return "no disponible" if numero is None else f"{numero:.{decimales}f}"

        lineas.append(f"Tiempo de pared promedio (s): {formato('pared')}")
        lineas.append(f"Tiempo de CPU promedio (s): {formato('cpu')}")
        lineas.append(f"Espera promedio de lectoras (us): {formato('prom_lectoras', 3)}")
        lineas.append(
            "Promedio de espera maxima de lectoras (us): "
            f"{formato('max_lectoras', 3)}"
        )
        lineas.append(f"Espera promedio de escritoras (us): {formato('prom_escritoras', 3)}")
        lineas.append(
            "Promedio de espera maxima de escritoras (us): "
            f"{formato('max_escritoras', 3)}"
        )
        lineas.append(
            "Promedio del maximo de lectoras simultaneas: "
            f"{formato('max_lectoras_simultaneas', 3)}"
        )

        concurrencias = valores("max_lectoras_simultaneas")
        if concurrencias:
            lineas.append(
                "Mayor concurrencia lectora observada en las cinco repeticiones: "
                f"{max(concurrencias):.0f}"
            )

        if modo == "atomic":
            lineas.append(
                f"Intentos fallidos por recurso ocupado promedio: "
                f"{formato('fallos_recurso', 1)}"
            )
            lineas.append(
                f"Intentos fallidos por escritoras esperando promedio: "
                f"{formato('fallos_prioridad', 1)}"
            )
            lineas.append(
                f"Intentos fallidos por CAS promedio: {formato('fallos_cas', 1)}"
            )
            totales = [
                r.get("fallos_recurso", 0)
                + r.get("fallos_prioridad", 0)
                + r.get("fallos_cas", 0)
                for r in registros
            ]
            if totales:
                lineas.append(
                    "Total de intentos fallidos promedio: "
                    f"{sum(totales) / len(totales):.1f}"
                )

    lineas.append("")


with path.open("a", encoding="utf-8") as archivo:
    archivo.write("\n".join(lineas) + "\n")

print(f"\nResultados E2 guardados en: {path}")
print(
    f"Total: {total_ejecuciones} | exitosas: {exitosas_shell} "
    f"| fallidas: {fallidas_shell}"
)

# Si faltan ejecuciones o alguna corrida fallo, el script termina con error
# pero conserva el archivo para poder inspeccionar el problema.
if total_ejecuciones != 50 or exitosas_shell != 50 or fallidas_shell != 0:
    print("Advertencia: revise resultados_e2.txt; no todas las ejecuciones fueron exitosas.", file=sys.stderr)
    sys.exit(1)
PY

ESTADO_PY=$?
if [ "$ESTADO_PY" -ne 0 ]; then
    echo "Error al generar el resumen de resultados E2." >&2
    exit "$ESTADO_PY"
fi
