#ifndef CONTROL_ATOMICO_RW_HPP
#define CONTROL_ATOMICO_RW_HPP

#include "ControlRW.hpp"

#include <atomic>
#include <cstdint>
#include <cstddef>
#include <stdexcept>
#include <thread>
#include <vector>

// Implementacion de prioridad de escritores usando una sola palabra atomica.
class ControlAtomicoRW : public ControlRW {
public:
    // R9 exige comprobar que uint64_t atomico no necesita un candado interno.
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
                  "std::atomic<uint64_t> debe ser siempre lock-free");

    // Cada hebra tiene un identificador (id_hebra) y escribe solamente
    // en su propia posicion de estadisticas. El total se consulta despues
    // de hacer join() a todas las hebras.
    struct Estadisticas {
        unsigned long long recurso_ocupado = 0;
        unsigned long long escritoras_esperando = 0;
        unsigned long long cas_fallido = 0;
    };

    explicit ControlAtomicoRW(std::size_t cantidad_hebras)
        : estadisticas(cantidad_hebras) {}

    void entrar_lectura() override {
        Estadisticas &stats = estadisticas_de_esta_hebra();

        for (;;) {
            // Obtenemos una fotografia completa del estado.
            const std::uint64_t actual = estado.load();
            const bool escritora_activa = (actual & BIT_ESCRITORA_ACTIVA) != 0;
            const std::uint64_t escritoras_pendientes =
                (actual >> DESPLAZAMIENTO_ESPERANDO) & MASCARA_CONTADOR;

            // La causa "recurso ocupado" tiene prioridad al clasificar fallos.
            if (escritora_activa) {
                ++stats.recurso_ocupado;
                std::this_thread::yield();
                continue;
            }

            // Prioridad de escritores: no se admiten nuevas lectoras si
            // existe al menos una escritora esperando.
            if (escritoras_pendientes > 0) {
                ++stats.escritoras_esperando;
                std::this_thread::yield();
                continue;
            }

            // Intentamos incrementar lectoras sobre EXACTAMENTE el estado
            // que acabamos de comprobar. El CAS es el punto de admision.
            const std::uint64_t nuevo = actual + 1;
            std::uint64_t esperado = actual;
            if (estado.compare_exchange_weak(esperado, nuevo)) {
                return; // admision exitosa
            }

            // Incluye cambios hechos por otra hebra y fallos espurios.
            ++stats.cas_fallido;
        }
    }

    void salir_lectura() override {
        // Las lectoras ocupan los 10 bits inferiores; restar uno decrementa
        // exclusivamente ese contador.
        estado.fetch_sub(1);
    }

    void entrar_escritura() override {
        Estadisticas &stats = estadisticas_de_esta_hebra();

        // Primero anunciamos que esta escritora esta esperando. Desde que
        // este fetch_add ocurre, las lectoras observan el contador > 0 y
        // dejan de ingresar.
        estado.fetch_add(UNIDAD_ESPERANDO);

        for (;;) {
            const std::uint64_t actual = estado.load();
            const std::uint64_t lectoras = actual & MASCARA_LECTORAS;
            const bool escritora_activa = (actual & BIT_ESCRITORA_ACTIVA) != 0;

            // Una escritora solo entra si no hay lectoras ni otra escritora.
            if (escritora_activa || lectoras > 0) {
                ++stats.recurso_ocupado;
                std::this_thread::yield();
                continue;
            }

            // Un solo CAS realiza ambos cambios requeridos por R9:
            // quitar esta escritora de "esperando" y marcarla "activa".
            const std::uint64_t nuevo =
                actual - UNIDAD_ESPERANDO + BIT_ESCRITORA_ACTIVA;
            std::uint64_t esperado = actual;
            if (estado.compare_exchange_weak(esperado, nuevo)) {
                return; // admision exitosa y exclusiva
            }

            ++stats.cas_fallido;
        }
    }

    void salir_escritura() override {
        // Solo la escritora admitida puede ejecutar esta resta; por tanto,
        // se limpia el bit de escritora activa sin tocar los otros campos.
        estado.fetch_sub(BIT_ESCRITORA_ACTIVA);
    }

    // Se llama despues de join(): ninguna hebra seguira modificando estos
    // contadores, por lo que podemos sumar sin sincronizacion adicional.
    Estadisticas obtener_estadisticas() const {
        Estadisticas total;
        for (const Estadisticas &s : estadisticas) {
            total.recurso_ocupado += s.recurso_ocupado;
            total.escritoras_esperando += s.escritoras_esperando;
            total.cas_fallido += s.cas_fallido;
        }
        return total;
    }

private:
    // Formato de la palabra de 64 bits:
    //   bits  0..9  : cantidad de lectoras activas (10 bits)
    //   bit      10: escritora activa (0 o 1)
    //   bits 11..20: escritoras esperando (10 bits)
    //   bits 21..63: reservados (se mantienen en cero)
    // Cada contador de 10 bits representa 0..1023. Como R1 limita
    // L + E <= 1000, ninguno puede superar 1000 y no hay desbordamiento.
    static constexpr unsigned DESPLAZAMIENTO_ESPERANDO = 11;
    static constexpr std::uint64_t MASCARA_CONTADOR = 0x3FFULL;
    static constexpr std::uint64_t MASCARA_LECTORAS = 0x3FFULL;
    static constexpr std::uint64_t BIT_ESCRITORA_ACTIVA = 1ULL << 10;
    static constexpr std::uint64_t UNIDAD_ESPERANDO = 1ULL << DESPLAZAMIENTO_ESPERANDO;

    std::atomic<std::uint64_t> estado{0};
    std::vector<Estadisticas> estadisticas;

    Estadisticas &estadisticas_de_esta_hebra() {
        if (id_hebra < 0 || static_cast<std::size_t>(id_hebra) >= estadisticas.size()) {
            throw std::logic_error("id_hebra no corresponde a una hebra registrada");
        }
        return estadisticas[static_cast<std::size_t>(id_hebra)];
    }
};

#endif // CONTROL_ATOMICO_RW_HPP
