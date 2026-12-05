# FLRNode

**Un enlace de radio punto a punto en 2,4 GHz con entrega garantizada:
una interfaz para Reticulum o una tubería serie transparente. Proyecto
de mantenimiento.**

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg?style=for-the-badge)](LICENSE)
[![CI](https://img.shields.io/github/actions/workflow/status/juanmicl/flrnode/ci.yml?style=for-the-badge&label=CI)](https://github.com/juanmicl/flrnode/actions/workflows/ci.yml)

[English README](README.md)

## Estado

FLRNode se conserva como referencia funcional y ya no se desarrolla
como producto. Un estudio de mercado de diciembre de 2026 no encontró
hueco para él como producto independiente: el WiFi de un ESP32 cubre
un enlace rápido sin licencia a menor precio, y LoRa cubre el alcance.

### Verificado en banco

Par de LilyGO T3S3, unos 2 m en interior, 2026-12-04 y 2026-12-05:

- Un par de puentes pasa `flrn test` a 260, 520 y 1040 kbps por radio.
- Tasa entregada para un conjunto de 255 tramas, mediana: 104 kbit/s a
  260 kbps, 163 kbit/s a 520 kbps, 210 kbit/s a 1040 kbps.
- Un CRC-16 en cada PDU L2 y en cada trama L3 (protocolo v2). Las
  tramas corrompidas a propósito en ambos extremos se rechazaron y se
  recuperaron; una pasada de 255 tramas en cada sentido salió intacta.
- Un nodo que se reinicia solo resincroniza (20 de 20 tramas tras el
  reinicio).
- Tests: 207 casos nativos, 12 entornos de compilación, 69 tests para
  la CLI de host.

### Sin verificar

- Alcance más allá de 2 m: todo se midió en interior, en banco.
- El nivel ESP-NOW (WEMOS D1 mini, ESP32) en hardware tras el
  protocolo v2.
- La aceptación ping-pong: 98,8 % de ida y vuelta el 2026-12-04
  frente al objetivo del 99 %.
- Un par que mezcle el protocolo v1 y el v2.
- El instalador de host y `flrn doctor` en una máquina limpia.

### Comportamiento conocido

Una LilyGO T3S3 retiene un paquete USB completo de 64 bytes hasta que
sale más salida, así que un host que espera una trama antes de enviar
la siguiente puede esperar unos segundos; no se pierde nada.

### Cifrado

El enlace FLRC no tiene cifrado propio. Reticulum cifra de extremo a
extremo; la tubería serie sola no va cifrada. ESP-NOW usa CCMP.

## Hardware

| Placa | Estado | Notas |
| --- | --- | --- |
| LilyGO T3S3 con SX1280 (sin PA) | Verificado en banco | 23,65 dólares en LilyGO el 2026-12-05; FLRC hasta 12 dBm |
| ESP32 DevKit | En el código, sin verificar en hardware tras el protocolo v2 | cableado en `docs/wiring.md` |
| WEMOS D1 mini (ESP8266) | En el código, sin verificar en hardware tras el protocolo v2 | cableado en `docs/wiring.md` |
| ESP32 con módulo SX1280 suelto | En el código, sin verificar en hardware tras el protocolo v2 | cableado en `docs/wiring.md` |

Cada puente se empareja con un solo par; los enlaces son punto a
punto.

## Inicio rápido

Para un par de LilyGO T3S3.

Clona el repositorio e instala la CLI de host y Reticulum (la
comprobación del instalador en máquina limpia, Gate 3 de
TEST-CHECKLIST, no se ha ejecutado):

```sh
git clone https://github.com/juanmicl/flrnode && cd flrnode
sh scripts/install.sh            # instala flrn (CLI de host) + rns, y lanza flrn setup
```

Flashea las dos placas con el firmware de puente, una cada vez:

```sh
PLATFORMIO_UPLOAD_FLAGS="--no-stub" \
    pio run -e t3s3_bridge -t upload --upload-port /dev/serial/by-id/<board-id>
```

La ruta `/dev/serial/by-id/` es el único nombre estable de una placa:
las dos comparten VID/PID y el número de `ttyACM*` cambia al
reconectar. `--no-stub` evita un handshake del stub de esptool que
falla de vez en cuando en una de las placas. Cada placa imprime una
línea de arranque con su `sid`: así se distinguen. `flrn scan` solo
lista puertos CH340; la T3S3 enumera como USB CDC nativo, así que pasa
sus puertos explícitamente.

Con rnsd parado:

```sh
flrn test /dev/ttyACM0 /dev/ttyACM1     # PASS por FLRC
flrn test /dev/ttyACM1 /dev/ttyACM0     # PASS en el otro sentido
flrn test -n 255 /dev/ttyACM0 /dev/ttyACM1     # saturación, mismo veredicto
flrn stats /dev/ttyACM0                 # contadores ARQ en vivo
```

## Cómo funciona

```
[Host A]                                [Host B]
  rnsd ── SerialInterface (HDLC)          rnsd
    │ USB serie @ 921600                   ▲
    ▼                                       │
┌─────────────────────────────┐   ┌────────┴──────────┐
│ Firmware FLRNode            │   │ Firmware FLRNode  │
│  ┌─────────┐  ┌──────────┐  │   │                   │
│  │ HDLC    │◄─┤ Transport│◄─┼───┼─► radio ──────────┤
│  │ framer  │  │ ESP-NOW  │  │ 2,4 GHz ISM          │
│  │ + frag. │  │ o FLRC   │  │   └───────────────────┘
│  └─────────┘  └──────────┘  │
│  LBT CSMA · stats · config  │
└─────────────────────────────┘
```

El núcleo es agnóstico al transporte: framing HDLC, fragmentación y
reensamblado, una capa ARQ con CRC-16 y estadísticas, todo tras una
sola interfaz de transporte. Hay dos transportes: ESP-NOW y FLRC
(SX1280). La especificación normativa es `docs/protocol.md`.

## Reutilizar la capa de enlace

- La capa de enlace vive en `firmware/src/core/`; la interfaz de
  transporte es `firmware/src/core/transport.h`.
- La especificación, con su matriz de conformidad, es
  `docs/protocol.md`.
- Los tests se ejecutan exactamente como los corre CI:

```sh
cd firmware
pio test -e native
pio test -e native_flrc
pio run

cd ../host/flrn
pip install -e ".[test]"
python -m pytest -q
```

## Radio y cumplimiento legal

- Banda de 2400-2483,5 MHz.
- Máximo 20 dBm de EIRP incluyendo la antena, según ETSI EN 300 328.
- Listen before talk siempre activo.
- Frecuencia por defecto 2440 MHz.
- Potencia de transmisión en el SX1280: 12 dBm por defecto, que es
  también el techo del firmware (el chip llega a 13 dBm).
- Una potencia configurada mayor se recorta al techo, nunca se
  rechaza.

Los valores por defecto están elegidos para mantenerse dentro de
ETSI EN 300 328. Consulta tus normas locales antes de transmitir.

## Números medidos

| Velocidad en aire | Tasa entregada (mediana, conjunto de 255 tramas) |
| --- | --- |
| 260 kbit/s | 104 kbit/s |
| 520 kbit/s | 163 kbit/s |
| 1040 kbit/s | 210 kbit/s |

Condiciones: `flrn test` con 255 tramas (50780 bytes) y 8 tramas en
vuelo; dos LilyGO T3S3 a unos 2 m en interior, antenas en las dos
placas, potencia TX por defecto, firmware de protocolo v2. Medido el
2026-12-05.

Ningún número simulado. Cada ejecución fechada está en `STATUS.md`.

## Lo que queda

Para quien retome el proyecto:

- La prueba de alcance caminando a 260 y 1040 kbps (paso 4 de
  TEST-CHECKLIST).
- El nivel ESP-NOW en hardware.
- La aceptación ping-pong.
- La matriz de benchmarks: `docs/benchmarks.md` nunca se escribió.
- Las pruebas pendientes del instalador de host y de `flrn doctor`.
- Un núcleo Arduino más nuevo (4.x), que puede acabar con el paquete
  USB retenido.
- Varios pares por puente.
- El web flasher, nunca empezado.

Hitos: M1 y M2 cerrados; M3 a M5 sin alcanzar y sin planificar.

## Contribuir

Se agradecen los issues y las correcciones. No hay hoja de ruta.

## Créditos

- [Mark Qvist](https://github.com/markqvist): Reticulum, LXMF, RNode
- [jgromes](https://github.com/jgromes/RadioLib): RadioLib

## Licencia

MIT. Ver [LICENSE](LICENSE).
