#include "ControlRW.hpp"
#include "ControlAtomicoRW.hpp"

#include <charconv>
#include <chrono>
#include <climits>
#include <exception>
#include <iostream>
#include <string_view>
#include <thread>
#include <vector>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <unordered_map>
#include <string>
#include <memory>
#include <time.h>
#include <iomanip>
#include <algorithm>

enum class Modo
{
    Cond,
    Atomic
};

struct Configuracion
{
    Modo modo;
    Politica politica;
    long L;
    long E;
    long K;
    long dur_lec_us;
    long dur_esc_us;
    bool traza_habilitada;
    bool fragmento_traza;
};

struct Registro
{
    long version = 0;
    long doble_version = 0;
};

struct Diagnostico
{
    std::atomic<long> lectoras_dentro{0};
    std::atomic<long> escritoras_dentro{0};
    std::atomic<long> max_lectoras{0};
    std::atomic<long> conflictos{0};
    std::atomic<long> lecturas_incoherentes{0};
};

// guarda el turno que recibe una hebra en entrar_escritura
// o entrar_lectura (thread_local hace que cada
// hebra tenga su propia copia de la variable)

thread_local long turno_hebra = -1;

// monitor principal
class MonitorRW : public ControlRW
{
public:
    // registrar_traza=false elimina tambien el costo de almacenar eventos.
    // Se usa con el argumento notraza durante las mediciones de E2.
    explicit MonitorRW(Politica p, bool registrar_traza = true)
        : politica(p), registrar_traza(registrar_traza) {}

    void entrar_lectura() override
    {
        std::unique_lock<std::mutex> lock(m);

        // se inicializa el turno en -1 por si la politica no
        // es FIFO
        long mi_turno = -1;

        if (politica == Politica::Fifo)
        {
            // si la politica es fifo el turno de la hebra
            // cambia al turno al siguiente +1
            turno_hebra = siguiente_turno++;
            mi_turno = turno_hebra;
        }

        // se registra la solicitud en la traza antes de
        // comenzar a esperar
        if (registrar_traza)
            traza.push_back({id_hebra, Tipo::Lectora, Accion::Pide, mi_turno});

        ++lectoras_esperando;

        puede_entrar.wait(lock, [this, mi_turno]
                          {

            //caso fifo
            if (politica == Politica::Fifo) {
                return mi_turno == turno_actual &&
                       !escritora_activa;
            }

            return !escritora_activa &&
                   (politica == Politica::Lectores ||
                    escritoras_esperando == 0); });

        --lectoras_esperando;
        ++lectoras_activas;

        // se registra la entrada en la traza
        if (registrar_traza)
            traza.push_back({id_hebra, Tipo::Lectora, Accion::Entra, mi_turno});

        // avanzamos el turno cuando la lectora entra, en lugar
        // de esperar a que salga. Esto permite que otras
        // lectoras con turnos consecutivos tambien puedan entrar
        // mientras la primera sigue leyendo.

        if (politica == Politica::Fifo)
        {
            // se evalua la evaluacion de la siguiente
            // solicitud
            ++turno_actual;
            puede_entrar.notify_all();
        }
    }

    void salir_lectura() override
    {
        std::lock_guard<std::mutex> lock(m);

        // se añade la operacion a la traza
        if (registrar_traza)
            traza.push_back({id_hebra, Tipo::Lectora, Accion::Sale, turno_hebra});

        --lectoras_activas;
        if (lectoras_activas == 0)
        {
            puede_entrar.notify_all();
        }
    }

    void entrar_escritura() override
    {
        std::unique_lock<std::mutex> lock(m);

        // turno por si la politica no es fifo
        long mi_turno = -1;

        if (politica == Politica::Fifo)
        {
            // si la politica es fifo el turno de la hebra
            // cambia al turno al siguiente +1
            turno_hebra = siguiente_turno++;
            mi_turno = turno_hebra;
        }

        // se registra la solicitud antes de esperar
        if (registrar_traza)
            traza.push_back({id_hebra, Tipo::Escritora, Accion::Pide, mi_turno});

        ++escritoras_esperando;

        puede_entrar.wait(lock, [this, mi_turno]
                          {
            if (politica == Politica::Fifo) {
                return mi_turno == turno_actual &&
                       !escritora_activa &&
                       lectoras_activas == 0;
            }

            return !escritora_activa &&
                   lectoras_activas == 0 &&
                   (politica == Politica::Escritores ||
                    lectoras_esperando == 0); });

        --escritoras_esperando;
        escritora_activa = true;

        // se registra la entrada
        if (registrar_traza)
            traza.push_back({id_hebra, Tipo::Escritora, Accion::Entra, mi_turno});
    }

    void salir_escritura() override
    {
        std::lock_guard<std::mutex> lock(m);

        // se registra la salida
        if (registrar_traza)
            traza.push_back({id_hebra, Tipo::Escritora, Accion::Sale, turno_hebra});

        escritora_activa = false;

        if (politica == Politica::Fifo)
        {
            // la escritora libera su turno al terminar.
            ++turno_actual;
        }

        puede_entrar.notify_all();
    }

    // se obtiene una copia de la traza en mutex
    // (permite veriricar la ejecucion)
    std::vector<AnotacionTraza> obtener_traza()
    {
        std::lock_guard<std::mutex> lock(m);
        return traza;
    }

private:
    Politica politica;
    bool registrar_traza;
    std::mutex m;
    std::condition_variable puede_entrar;
    long lectoras_activas = 0;
    long lectoras_esperando = 0;
    long escritoras_esperando = 0;
    bool escritora_activa = false;

    // traza de admision
    std::vector<AnotacionTraza> traza;

    // variables de control de FIFO
    long siguiente_turno = 0;
    long turno_actual = 0;
};

void mostrar_uso(const char *programa)
{
    std::cerr << "Uso: " << programa
              << " <modo> <politica> <L> <E> <K>"
              << " <dur_lec_us> <dur_esc_us> [notraza|fragmento]\n";
}

// conversion estricta que no admite texto adicional, decimales ni desbordamiento.
bool leer_long(std::string_view texto, long &resultado)
{
    const auto conversion = std::from_chars(texto.data(), texto.data() + texto.size(), resultado);
    return conversion.ec == std::errc{} && conversion.ptr == texto.data() + texto.size();
}

bool leer_configuracion(int argc, char *argv[], Configuracion &c)
{
    if (argc != 8 && argc != 9)
    {
        std::cerr << "Error: cantidad de argumentos incorrecta.\n";
        return false;
    }

    const std::string_view modo = argv[1];
    if (modo == "cond")
    {
        c.modo = Modo::Cond;
    }
    else if (modo == "atomic")
    {
        c.modo = Modo::Atomic;
    }
    else
    {
        std::cerr << "Error: modo invalido.\n";
        return false;
    }

    const std::string_view politica = argv[2];
    if (politica == "lectores")
    {
        c.politica = Politica::Lectores;
    }
    else if (politica == "escritores")
    {
        c.politica = Politica::Escritores;
    }
    else if (politica == "fifo")
    {
        c.politica = Politica::Fifo;
    }
    else
    {
        std::cerr << "Error: politica invalida.\n";
        return false;
    }

    if (c.modo == Modo::Atomic && c.politica != Politica::Escritores)
    {
        std::cerr << "Error: modo atomic solo permite politica escritores.\n";
        return false;
    }

    if (!leer_long(argv[3], c.L) || !leer_long(argv[4], c.E) ||
        !leer_long(argv[5], c.K) || !leer_long(argv[6], c.dur_lec_us) ||
        !leer_long(argv[7], c.dur_esc_us))
    {
        std::cerr << "Error: parametros numericos invalidos.\n";
        return false;
    }

    if (c.L < 1 || c.E < 1 || c.L > 1000 - c.E)
    {
        std::cerr << "Error: se requiere L >= 1, E >= 1 y L + E <= 1000.\n";
        return false;
    }

    if (c.K < 1 || c.dur_lec_us < 0 || c.dur_esc_us < 0)
    {
        std::cerr << "Error: K >= 1 y ambas duraciones >= 0.\n";
        return false;
    }

    // se comprueban los productos sin multiplicar para evitar desbordamientos.
    if (c.K > LONG_MAX / (2 * c.E) || c.K > LONG_MAX / (c.L + c.E))
    {
        std::cerr << "Error: 2*E*K o (L+E)*K no cabe en long.\n";
        return false;
    }

    c.traza_habilitada = true;
    c.fragmento_traza = false;

    if (argc == 9)
    {
        const std::string_view opcion = argv[8];

        if (opcion == "notraza")
        {
            c.traza_habilitada = false;
        }
        else if (opcion == "fragmento")
        {
            c.fragmento_traza = true;
        }
        else
        {
            std::cerr << "Error: argumento opcional invalido.\n";
            return false;
        }
    }
    return true;
}

void simular_trabajo(long duracion_us)
{
    if (duracion_us > 0)
    {
        std::this_thread::sleep_for(std::chrono::microseconds(duracion_us));
    }
}

// Estadisticas locales de espera. Cada hebra escribe solo en su propia
// posicion del vector, por lo que no se necesita otro mutex para medir.
struct EstadisticasEspera
{
    long solicitudes = 0;
    long double suma_ns = 0.0L;
    long long maximo_ns = 0;

    void registrar(std::chrono::steady_clock::duration duracion)
    {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(duracion).count();
        ++solicitudes;
        suma_ns += static_cast<long double>(ns);
        maximo_ns = std::max(maximo_ns, static_cast<long long>(ns));
    }
};

void ejecutar_lectora(ControlRW &control, const Registro &registro,
                      Diagnostico &diagnostico, long k, long duracion_us,
                      EstadisticasEspera *espera)
{
    for (long op = 0; op < k; ++op)
    {
        // E2 mide desde justo antes de entrar_lectura() hasta su retorno.
        if (espera != nullptr)
        {
            const auto inicio_espera = std::chrono::steady_clock::now();
            control.entrar_lectura();
            espera->registrar(std::chrono::steady_clock::now() - inicio_espera);
        }
        else
        {
            control.entrar_lectura();
        }

        const long lectoras = diagnostico.lectoras_dentro.fetch_add(1) + 1;
        if (diagnostico.escritoras_dentro.load() != 0)
        {
            ++diagnostico.conflictos;
        }

        long maximo = diagnostico.max_lectoras.load();
        while (lectoras > maximo &&
               !diagnostico.max_lectoras.compare_exchange_weak(maximo, lectoras))
        {
        }

        const long version = registro.version;
        const long doble_version = registro.doble_version;
        if (doble_version != 2 * version)
        {
            ++diagnostico.lecturas_incoherentes;
        }
        simular_trabajo(duracion_us);

        --diagnostico.lectoras_dentro;
        control.salir_lectura();
    }
}

void ejecutar_escritora(ControlRW &control, Registro &registro,
                        Diagnostico &diagnostico, long k, long duracion_us,
                        EstadisticasEspera *espera)
{
    for (long op = 0; op < k; ++op)
    {
        // E2 mide desde justo antes de entrar_escritura() hasta su retorno.
        if (espera != nullptr)
        {
            const auto inicio_espera = std::chrono::steady_clock::now();
            control.entrar_escritura();
            espera->registrar(std::chrono::steady_clock::now() - inicio_espera);
        }
        else
        {
            control.entrar_escritura();
        }

        if (diagnostico.escritoras_dentro.fetch_add(1) + 1 != 1 ||
            diagnostico.lectoras_dentro.load() != 0)
        {
            ++diagnostico.conflictos;
        }

        ++registro.version;
        registro.doble_version = 2 * registro.version;
        simular_trabajo(duracion_us);

        --diagnostico.escritoras_dentro;
        control.salir_escritura();
    }
}

// clock_gettime con CLOCK_PROCESS_CPUTIME_ID mide el CPU consumido por
// todas las hebras del proceso, no solo por la hebra principal.
bool leer_reloj_cpu(timespec &marca)
{
    return clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &marca) == 0;
}

double diferencia_segundos(const timespec &inicio, const timespec &fin)
{
    long segundos = fin.tv_sec - inicio.tv_sec;
    long nanosegundos = fin.tv_nsec - inicio.tv_nsec;
    if (nanosegundos < 0)
    {
        --segundos;
        nanosegundos += 1000000000L;
    }
    return static_cast<double>(segundos) +
           static_cast<double>(nanosegundos) / 1000000000.0;
}

EstadisticasEspera combinar_esperas(const std::vector<EstadisticasEspera> &por_hebra,
                                    std::size_t inicio, std::size_t fin)
{
    EstadisticasEspera total;
    for (std::size_t i = inicio; i < fin; ++i)
    {
        total.solicitudes += por_hebra[i].solicitudes;
        total.suma_ns += por_hebra[i].suma_ns;
        total.maximo_ns = std::max(total.maximo_ns, por_hebra[i].maximo_ns);
    }
    return total;
}

double promedio_us(const EstadisticasEspera &e)
{
    return e.solicitudes == 0
        ? 0.0
        : static_cast<double>(e.suma_ns / e.solicitudes / 1000.0L);
}

double maximo_us(const EstadisticasEspera &e)
{
    return static_cast<double>(e.maximo_ns) / 1000.0;
}

//guarda estadisticas que demuestran que las politicas de 
//lectores y escritores están funcionando de acuerdo con sus
//respectivas reglas

struct Evidencia
{
    long lectores_con_escritoras_pendientes = 0;
    long escritores_lectoras_con_escritoras_pendientes = 0;
    long fifo_lectoras_con_lectoras_activas = 0;
};

bool verificar_traza(
    const std::vector<AnotacionTraza> &traza,
    Politica politica)
{
    long lectoras_activas = 0;
    long escritoras_activas = 0;

    long lectoras_pendientes = 0;
    long escritoras_pendientes = 0;

    long entradas_fifo = 0;

    Evidencia evidencia;

    // Solicitudes que pidieron entrar y todavía no entran.
    std::unordered_map<int, AnotacionTraza> pendientes;

    // Hebras que actualmente están dentro del recurso.
    std::unordered_map<int, AnotacionTraza> activas;

    bool correcto = true;

    auto violacion = [&](long i, const std::string &regla)
    {
        std::cerr << "Violacion en anotacion " << i
                  << ": " << regla << '\n';
        correcto = false;
    };

    for (long i = 0; i < static_cast<long>(traza.size()); ++i)
    {
        const auto &a = traza[i];

        switch (a.accion)
        {

        case Accion::Pide:
        {

            // Una hebra no puede tener dos solicitudes pendientes.
            if (pendientes.count(a.hebra) != 0 ||
                activas.count(a.hebra) != 0)
            {
                violacion(i, "Solicitud duplicada de una hebra");
                break;
            }

            pendientes[a.hebra] = a;

            if (a.tipo == Tipo::Lectora)
            {
                ++lectoras_pendientes;

                if (politica == Politica::Escritores &&
                    escritoras_pendientes > 0)
                {
                    ++evidencia.escritores_lectoras_con_escritoras_pendientes;
                }

                // Con prioridad de lectores, si no hay escritora
                // activa, la lectora debe entrar inmediatamente.
                if (politica == Politica::Lectores &&
                    escritoras_activas == 0)
                {

                    if (i + 1 >= static_cast<long>(traza.size()) ||
                        traza[i + 1].accion != Accion::Entra ||
                        traza[i + 1].hebra != a.hebra ||
                        traza[i + 1].tipo != Tipo::Lectora ||
                        traza[i + 1].turno != a.turno)

                    {

                        violacion(i,
                                  "Una lectora pidio sin escritora activa "
                                  "pero no entro inmediatamente");
                    }
                }
            }
            else
            {
                ++escritoras_pendientes;
            }

            break;
        }

        case Accion::Entra:
        {

            auto it = pendientes.find(a.hebra);

            if (it == pendientes.end())
            {
                violacion(i, "Entra sin una solicitud Pide previa");
                break;
            }

            if (it->second.tipo != a.tipo ||
                it->second.turno != a.turno)
            {
                violacion(i, "Tipo o turno distinto al de Pide");
                break;
            }

            // Dejar de considerar esta solicitud pendiente.
            if (a.tipo == Tipo::Lectora)
            {
                --lectoras_pendientes;
            }
            else
            {
                --escritoras_pendientes;
            }

            pendientes.erase(it);

            if (a.tipo == Tipo::Lectora)
            {

                // Regla de exclusion mutua: no leer mientras
                // una escritora esta activa.
                if (escritoras_activas != 0)
                {
                    violacion(i,
                              "Una lectora entro mientras habia "
                              "una escritora activa");
                }

                // Prioridad de escritores.
                if (politica == Politica::Escritores &&
                    escritoras_pendientes > 0)
                {
                    violacion(i,
                              "Una lectora entro mientras habia "
                              "escritoras pendientes");
                }

                // Evidencia de prioridad de lectores.
                if (politica == Politica::Lectores &&
                    escritoras_pendientes > 0)
                {
                    ++evidencia.lectores_con_escritoras_pendientes;
                }

                // Evidencia de admision simultanea FIFO.
                if (politica == Politica::Fifo &&
                    lectoras_activas > 0)
                {
                    ++evidencia.fifo_lectoras_con_lectoras_activas;
                }

                ++lectoras_activas;
            }
            else
            {

                // Una escritora necesita exclusividad total.
                if (escritoras_activas != 0 ||
                    lectoras_activas != 0)
                {
                    violacion(i,
                              "Una escritora entro mientras habia "
                              "lectoras o escritoras activas");
                }

                // Prioridad de lectores.
                if (politica == Politica::Lectores &&
                    lectoras_pendientes > 0)
                {
                    violacion(i,
                              "Una escritora entro mientras habia "
                              "lectoras pendientes");
                }

                ++escritoras_activas;
            }

            // FIFO: el k-esimo Entra debe tener turno k.
            if (politica == Politica::Fifo)
            {
                if (a.turno != entradas_fifo)
                {
                    violacion(i,
                              "El turno de entrada no respeta FIFO");
                }

                ++entradas_fifo;
            }

            activas[a.hebra] = a;

            break;
        }

        case Accion::Sale:
        {

            auto it = activas.find(a.hebra);

            if (it == activas.end())
            {
                violacion(i, "Sale sin una entrada previa");
                break;
            }

            if (it->second.turno != a.turno ||
                it->second.tipo != a.tipo)
            {
                violacion(i, "Tipo o turno incorrecto en Sale");
            }

            // Utilizar el tipo de la entrada registrada.
            if (it->second.tipo == Tipo::Lectora)
            {
                --lectoras_activas;
            }
            else
            {
                --escritoras_activas;
            }

            activas.erase(it);

            break;
        }
        }
    }

    if (!pendientes.empty())
    {
        std::cerr << "Error: quedaron solicitudes pendientes.\n";
        correcto = false;
    }

    if (!activas.empty())
    {
        std::cerr << "Error: quedaron hebras dentro del recurso.\n";
        correcto = false;
    }

    // Comprobar que los contadores reconstruidos terminaron en cero.
    if (lectoras_activas != 0 ||
        escritoras_activas != 0 ||
        lectoras_pendientes != 0 ||
        escritoras_pendientes != 0)
    {
        violacion(traza.size(), "Los contadores finales no son cero");
    }

    std::cout << "\n--- Evidencia de politicas ---\n";

    std::cout << "Lectores: lectoras que entraron mientras "
              << "habia escritoras pendientes: "
              << evidencia.lectores_con_escritoras_pendientes
              << '\n';

    std::cout << "Escritores: lectoras que pidieron mientras "
              << "habia escritoras pendientes: "
              << evidencia.escritores_lectoras_con_escritoras_pendientes
              << '\n';

    std::cout << "FIFO: lectoras que entraron mientras "
              << "otra lectora estaba activa: "
              << evidencia.fifo_lectoras_con_lectoras_activas
              << '\n';

    return correcto;
}
    
void imprimir_fragmento_traza(
    const std::vector<AnotacionTraza> &traza,
    Politica politica)
{
    long lectoras_activas = 0;
    long escritoras_pendientes = 0;

    long inicio = -1;
    long fin = -1;

    int hebra_objetivo = -1;

    std::unordered_map<int, long> entradas_lectoras;

    for (long i = 0; i < static_cast<long>(traza.size()); ++i)
    {
        const auto &a = traza[i];

        if (a.accion == Accion::Pide &&
            a.tipo == Tipo::Escritora)
        {
            ++escritoras_pendientes;
        }

        // POLITICA DE LECTORES:
        // Una lectora entra mientras hay escritoras esperando.
        if (politica == Politica::Lectores &&
            a.tipo == Tipo::Lectora &&
            a.accion == Accion::Entra &&
            escritoras_pendientes > 0)
        {
            inicio = i;
            fin = i;
            break;
        }

        // POLITICA DE ESCRITORES:
        // Una lectora solicita acceso mientras hay escritoras pendientes.
        if (politica == Politica::Escritores)
        {
            if (a.accion == Accion::Pide &&
                a.tipo == Tipo::Lectora &&
                escritoras_pendientes > 0 &&
                inicio == -1)
            {
                inicio = i;
                hebra_objetivo = a.hebra;
            }

            if (a.accion == Accion::Entra &&
                a.tipo == Tipo::Lectora &&
                a.hebra == hebra_objetivo &&
                inicio != -1)
            {
                fin = i;
                break;
            }
        }

        // POLITICA FIFO:
        // Una segunda lectora entra mientras otra sigue activa.
        if (politica == Politica::Fifo)
        {
            if (a.accion == Accion::Entra &&
                a.tipo == Tipo::Lectora)
            {
                if (lectoras_activas > 0)
                {
                    inicio = entradas_lectoras.begin()->second;
                    fin = i;
                    break;
                }

                entradas_lectoras[a.hebra] = i;
                ++lectoras_activas;
            }
        }

        // Actualizar estado después de procesar el evento.
        if (a.accion == Accion::Entra &&
            a.tipo == Tipo::Escritora)
        {
            --escritoras_pendientes;
        }

        if (a.accion == Accion::Sale &&
            a.tipo == Tipo::Lectora)
        {
            if (lectoras_activas > 0)
                --lectoras_activas;

            entradas_lectoras.erase(a.hebra);
        }
    }

    const char *nombre_politica =
        politica == Politica::Lectores ? "lectores" :
        politica == Politica::Escritores ? "escritores" : "fifo";

    std::cout << "\n--- Fragmento de traza: "
              << nombre_politica << " ---\n";

    if (inicio == -1 || fin == -1)
    {
        std::cout << "No se encontro un fragmento que demuestre "
                  << "la situacion buscada en esta ejecucion.\n";
        return;
    }

    const long desde = inicio > 4 ? inicio - 4 : 0;
    const long hasta =
        std::min(fin + 4, static_cast<long>(traza.size()) - 1);

    for (long i = desde; i <= hasta; ++i)
    {
        const auto &a = traza[i];

        const char *tipo =
            a.tipo == Tipo::Lectora ? "Lectora" : "Escritora";

        const char *accion =
            a.accion == Accion::Pide ? "Pide" :
            a.accion == Accion::Entra ? "Entra" : "Sale";

        std::cout << "[" << i << "] "
                  << "Hebra " << a.hebra << " | "
                  << tipo << " | "
                  << accion;

        if (a.turno >= 0)
            std::cout << " | Turno " << a.turno;

        std::cout << '\n';
    }
}


int main(int argc, char *argv[])
{
    Configuracion c{};
    if (!leer_configuracion(argc, argv, c))
    {
        mostrar_uso(argv[0]);
        return 1;
    }

    Registro registro;
    Diagnostico diagnostico;

    // Ambas implementaciones comparten la interfaz ControlRW. En modo
    // cond se conserva el monitor de los requisitos anteriores; en modo
    // atomic se utiliza nuestra clase basada exclusivamente en atomicos.
    std::unique_ptr<ControlRW> control;
    MonitorRW *monitor = nullptr;
    ControlAtomicoRW *atomico = nullptr;

    if (c.modo == Modo::Cond)
    {
        auto instancia = std::make_unique<MonitorRW>(c.politica, c.traza_habilitada);
        monitor = instancia.get();
        control = std::move(instancia);
    }
    else
    {
        auto instancia = std::make_unique<ControlAtomicoRW>(
            static_cast<std::size_t>(c.L + c.E));
        atomico = instancia.get();
        control = std::move(instancia);
    }

    std::vector<std::thread> hebras;
    // Si se usa notraza, estamos midiendo E2: se toma el tiempo de espera
    // de cada llamada. En E1 evitamos este costo adicional de instrumentacion.
    const bool medir_espera = !c.traza_habilitada;
    std::vector<EstadisticasEspera> esperas_por_hebra(
        static_cast<std::size_t>(c.L + c.E));

    // Ambas mediciones cubren la misma region: antes de crear las hebras
    // y hasta despues de completar todos los join().
    timespec inicio_cpu{}, fin_cpu{};
    const bool cpu_inicio_ok = leer_reloj_cpu(inicio_cpu);
    const auto inicio_real = std::chrono::steady_clock::now();

    try
    {
        hebras.reserve(c.L + c.E);
        for (long i = 0; i < c.L; ++i)
        {
            hebras.emplace_back([&, i]
            {
                // Identificador logico de esta hebra lectora.
                id_hebra = static_cast<int>(i);
                EstadisticasEspera *espera = medir_espera
                    ? &esperas_por_hebra[static_cast<std::size_t>(i)] : nullptr;
                ejecutar_lectora(*control, registro, diagnostico,
                                 c.K, c.dur_lec_us, espera);
            });
        }
        for (long i = 0; i < c.E; ++i)
        {
            hebras.emplace_back([&, i]
            {
                // Los identificadores de escritoras comienzan despues de L.
                id_hebra = static_cast<int>(c.L + i);
                EstadisticasEspera *espera = medir_espera
                    ? &esperas_por_hebra[static_cast<std::size_t>(c.L + i)] : nullptr;
                ejecutar_escritora(*control, registro, diagnostico,
                                   c.K, c.dur_esc_us, espera);
            });
        }
    }
    catch (const std::exception &e)
    {
        std::cerr << "Error al crear hebras: " << e.what() << '\n';
        for (auto &hebra : hebras)
        {
            hebra.join();
        }

        // Si la creacion de hebras falla, ya esperamos a todas las que
        // alcanzaron a crearse. No se declara una ejecucion completa.
        return 1;
    }

    for (auto &hebra : hebras)
    {
        hebra.join();
    }
    // Se detienen ambos relojes una vez que todas las hebras terminaron.
    const auto fin_real = std::chrono::steady_clock::now();
    const bool cpu_fin_ok = leer_reloj_cpu(fin_cpu);

    const double tiempo_real =
        std::chrono::duration<double>(fin_real - inicio_real).count();
    const double tiempo_cpu = cpu_inicio_ok && cpu_fin_ok
        ? diferencia_segundos(inicio_cpu, fin_cpu)
        : -1.0;

    // La traza R6 corresponde al monitor. La version atomica no mantiene
    // una traza protegida por mutex: sus resultados se verifican con R2 y R10.
bool politica_ok = true;
bool traza_verificada = false;

if (monitor != nullptr && c.traza_habilitada)
{
    std::vector<AnotacionTraza> traza = monitor->obtener_traza();

    politica_ok = verificar_traza(traza, c.politica);
    traza_verificada = true;

    std::cout << "politica_ok: "
              << (politica_ok ? "SI" : "NO") << '\n';

    if (politica_ok)
    {
        std::cout << "La traza cumple las reglas de admision.\n";
    }
    else
    {
        std::cerr << "Error: la traza contiene violaciones.\n";
    }
    if (c.fragmento_traza)
{
    imprimir_fragmento_traza(traza, c.politica);
}
}

    // Se calcula despues de join(), por lo que
    // ninguna hebra sigue modificando el registro ni los diagnosticos.
    const long total_escrituras = c.E * c.K;
    const long inconsistencias = diagnostico.lecturas_incoherentes.load();
    const long conflictos = diagnostico.conflictos.load();
    const long lectoras_finales = diagnostico.lectoras_dentro.load();
    const long escritoras_finales = diagnostico.escritoras_dentro.load();
    const bool correcto =
        registro.version == total_escrituras &&
        registro.doble_version == 2 * total_escrituras &&
        inconsistencias == 0 && conflictos == 0 &&
        lectoras_finales == 0 && escritoras_finales == 0;

    const char *nombre_modo = c.modo == Modo::Cond ? "cond" : "atomic";
    const char *nombre_politica =
        c.politica == Politica::Lectores ? "lectores" :
        c.politica == Politica::Escritores ? "escritores" : "fifo";

    std::cout << "\n--- Resumen de ejecucion ---\n";
    std::cout << "modo: " << nombre_modo << '\n';
    std::cout << "politica: " << nombre_politica << '\n';
    std::cout << "hebras lectoras: " << c.L << '\n';
    std::cout << "hebras escritoras: " << c.E << '\n';
    std::cout << "operaciones por hebra: " << c.K << '\n';
    std::cout << "operaciones totales: " << (c.L + c.E) * c.K << '\n';
    std::cout << "version final: " << registro.version << '\n';
    std::cout << "doble_version final: " << registro.doble_version << '\n';
    std::cout << "inconsistencias de lectura: " << inconsistencias << '\n';
    std::cout << "conflictos de exclusion: " << conflictos << '\n';
    std::cout << "lectoras dentro al finalizar: " << lectoras_finales << '\n';
    std::cout << "escritoras dentro al finalizar: " << escritoras_finales << '\n';
    std::cout << "maximo de lectoras simultaneas: "
              << diagnostico.max_lectoras.load() << '\n';
    std::cout << "correcto: " << (correcto ? "SI" : "NO") << '\n';
    std::cout << std::fixed << std::setprecision(6);
    std::cout << "tiempo real (s): " << tiempo_real << '\n';

if (tiempo_cpu >= 0.0)
{
    std::cout << "tiempo CPU (s): "
              << tiempo_cpu << '\n';
}
else
{
    std::cout << "tiempo CPU (s): no disponible\n";
}

    // Las esperas se agregan despues de join(): cada posicion fue escrita
    // exclusivamente por su propia hebra. Los maximos corresponden a una
    // solicitud individual durante esta ejecucion.
    if (medir_espera)
    {
        const auto espera_lectoras = combinar_esperas(
            esperas_por_hebra, 0, static_cast<std::size_t>(c.L));
        const auto espera_escritoras = combinar_esperas(
            esperas_por_hebra, static_cast<std::size_t>(c.L),
            static_cast<std::size_t>(c.L + c.E));

        std::cout << std::fixed << std::setprecision(3);
        std::cout << "solicitudes medidas lectoras: " << espera_lectoras.solicitudes << '\n';
        std::cout << "espera promedio lectoras (us): " << promedio_us(espera_lectoras) << '\n';
        std::cout << "espera maxima lectoras (us): " << maximo_us(espera_lectoras) << '\n';
        std::cout << "solicitudes medidas escritoras: " << espera_escritoras.solicitudes << '\n';
        std::cout << "espera promedio escritoras (us): " << promedio_us(espera_escritoras) << '\n';
        std::cout << "espera maxima escritoras (us): " << maximo_us(espera_escritoras) << '\n';
    }

    // Las estadisticas atomicas se suman despues de join(), cuando ninguna
    // hebra puede seguir modificando su propio conjunto de contadores.
    if (atomico != nullptr)
    {
        const auto fallos = atomico->obtener_estadisticas();
        std::cout << "intentos fallidos por recurso ocupado: "
                  << fallos.recurso_ocupado << '\n';
        std::cout << "intentos fallidos por escritoras esperando: "
                  << fallos.escritoras_esperando << '\n';
        std::cout << "intentos fallidos por CAS: "
                  << fallos.cas_fallido << '\n';
    }

    return (correcto && (!traza_verificada || politica_ok)) ? 0 : 1;
}
