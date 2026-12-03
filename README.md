# Tarea 2 - Lectores y escritores

## Requisitos

Un compilador C++17 (por ejemplo, `g++`), `make`, soporte para `std::thread` y Linux/POSIX para la medicion de CPU mediante `clock_gettime(CLOCK_PROCESS_CPUTIME_ID)`.

## Compilacion

```sh
make
```

Esto genera un unico ejecutable `rw`, que contiene ambas implementaciones.

## Uso

```sh
./rw <modo> <politica> <L> <E> <K> <dur_lec_us> <dur_esc_us> [notraza|fragmento]
```

- `modo`: `cond` o `atomic`.
- `politica`: `lectores`, `escritores` o `fifo`.
- `atomic` solo admite la politica `escritores`.
- `notraza` desactiva realmente el registro de eventos en el monitor y activa las metricas de espera utilizadas en E2.
- `fragmento` imprime un fragmento representativo de la traza para las pruebas E1.

Ejemplos:

```sh
./rw cond lectores 3 2 5 1000 2000
./rw cond escritores 2 2 3 0 0 notraza
./rw atomic escritores 2 2 3 0 0 notraza
./rw cond fifo 8 8 100 0 0 fragmento
```

## Pruebas E1

El script original de E1 se conserva sin cambios:

```sh
./ejecutar_pruebas.sh
```

Genera `resultados_pruebas.txt` con las 100 ejecuciones solicitadas. No se debe ejecutar E1 nuevamente si se desea conservar el archivo de resultados ya entregado.

## Pruebas E2

E2 utiliza el mismo ejecutable `rw` y compara `cond escritores` contra `atomic escritores`, siempre con `notraza`. El script usa las cinco configuraciones de E1, pero cambia a `K=10000` en el caso `L=8, E=8`, con duraciones cero.

```sh
chmod +x ejecutar_pruebas_e2.sh
./ejecutar_pruebas_e2.sh
```

El script compila `rw` mediante `make`, ejecuta cinco repeticiones de cada modo y configuracion (50 ejecuciones en total) y genera un unico archivo: `resultados_e2.txt`.

Ese archivo contiene la salida de cada ejecucion individual y, al final, los promedios de las cinco repeticiones para cada configuracion. Incluye tiempo de pared, tiempo de CPU, espera promedio y maxima de lectoras y escritoras, maximo de lectoras simultaneas y, para `atomic`, los intentos fallidos de admision separados por causa.
