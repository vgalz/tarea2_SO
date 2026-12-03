
#!/usr/bin/env bash

# Ejecucion automatica de las pruebas E1.
# 5 configuraciones x 4 variantes x 5 repeticiones = 100 ejecuciones.

ARCHIVO_RESULTADOS="resultados_pruebas.txt"
REPETICIONES=5

CONFIGURACIONES=(
    "1 1 20 500 500"
    "6 2 100 200 500"
    "2 6 100 500 200"
    "8 8 100 0 0"
    "8 1 200 1000 100"
)

# Compilar antes de ejecutar las pruebas.
echo "Compilando..."
if ! make; then
    echo "Error: no se pudo compilar."
    exit 1
fi

# Crear o sobrescribir el archivo de resultados.
{
    echo "=========================================="
    echo "RESULTADOS DE PRUEBAS E1"
    echo "Repeticiones por configuracion: $REPETICIONES"
    echo "=========================================="
} > "$ARCHIVO_RESULTADOS"

TOTAL=0
EXITOSAS=0
FALLIDAS=0

for CONFIG in "${CONFIGURACIONES[@]}"; do
    read -r L E K DUR_LEC DUR_ESC <<< "$CONFIG"

    {
        echo
        echo "##########################################"
        echo "CONFIGURACION: L=$L E=$E K=$K"
        echo "dur_lec_us=$DUR_LEC dur_esc_us=$DUR_ESC"
        echo "##########################################"
    } >> "$ARCHIVO_RESULTADOS"

    # Version con mutex y variables de condicion.
    for POLITICA in lectores escritores fifo; do
        for ((REP=1; REP<=REPETICIONES; REP++)); do
            TOTAL=$((TOTAL + 1))

            {
                echo
                echo "------------------------------------------"
                echo "Ejecucion $TOTAL"
                echo "Modo: cond | Politica: $POLITICA"
                echo "Repeticion: $REP/$REPETICIONES"
                echo "------------------------------------------"
            } >> "$ARCHIVO_RESULTADOS"

            ./rw cond "$POLITICA" "$L" "$E" "$K" \
                "$DUR_LEC" "$DUR_ESC" \
                >> "$ARCHIVO_RESULTADOS" 2>&1

            if [ $? -eq 0 ]; then
                EXITOSAS=$((EXITOSAS + 1))
            else
                FALLIDAS=$((FALLIDAS + 1))
            fi
        done
    done

    # Version atomica: solamente prioridad de escritores.
    for ((REP=1; REP<=REPETICIONES; REP++)); do
        TOTAL=$((TOTAL + 1))

        {
            echo
            echo "------------------------------------------"
            echo "Ejecucion $TOTAL"
            echo "Modo: atomic | Politica: escritores"
            echo "Repeticion: $REP/$REPETICIONES"
            echo "------------------------------------------"
        } >> "$ARCHIVO_RESULTADOS"

        ./rw atomic escritores "$L" "$E" "$K" \
            "$DUR_LEC" "$DUR_ESC" \
            >> "$ARCHIVO_RESULTADOS" 2>&1

        if [ $? -eq 0 ]; then
            EXITOSAS=$((EXITOSAS + 1))
        else
            FALLIDAS=$((FALLIDAS + 1))
        fi
    done
done

{
    echo
    echo "=========================================="
    echo "RESUMEN GLOBAL"
    echo "=========================================="
    echo "Total de ejecuciones: $TOTAL"
    echo "Ejecuciones exitosas: $EXITOSAS"
    echo "Ejecuciones fallidas: $FALLIDAS"
    echo "=========================================="
} >> "$ARCHIVO_RESULTADOS"

echo
echo "Pruebas finalizadas."
echo "Total: $TOTAL"
echo "Exitosas: $EXITOSAS"
echo "Fallidas: $FALLIDAS"
echo "Resultados guardados en: $ARCHIVO_RESULTADOS"
