# Hardware CAUCE

## Estado

**Aún sin hardware físico comprado.** Cada driver de abajo está cubierto por tests en host
contra buses simulados (I2C, UART, ADC, 1-Wire) y el firmware compila para ESP32, pero nada de
esto estuvo todavía en una placa. Las cifras de datasheet son del fabricante, no nuestras.

## Estación piloto (4 estaciones idénticas + nodo central)

Todos los sensores son opcionales y están **apagados por defecto**: un sensor se habilita con
su clave de config solo donde está instalado, y un nodo al que le falta uno sigue midiendo todo
lo demás. Un sensor habilitado que no responde al arrancar queda registrado como
`SENSOR_ABSENT` y se omite.

| Variable(s) | Componente | Bus / pin | Clave de config | Driver |
|---|---|---|---|---|
| air_temperature, relative_humidity, pressure | BME280 | I2C 0x76/0x77 | siempre activo | `Bme280Driver` |
| illuminance | BH1750 | I2C 0x23 | `light_enabled` | `Bh1750Driver` |
| pm1, pm2_5, pm10 | Plantower PMS5003 (alternativa) | UART1 RX GPIO2, 9600 baudios | `pm_enabled`, `pm_pms5003` | `Pms5003Driver` |
| pm1, pm2_5, pm4, pm10 | Sensirion SPS30 (piloto) | I2C 0x69 | `pm_enabled` | `Sps30Driver` |
| co2 | Winsen MH-Z19C (NDIR) | UART2 RX 16 / TX 17, 9600 baudios | `co2_enabled` | `Mhz19Driver` |
| uv_index | Lite-On LTR390 (piloto) | I2C 0x53 | `uv_enabled`, `uv_ltr390` | `Ltr390Driver` |
| uv_index, uva_index, uvb_index | Vishay VEML6075 (alternativa, discontinuado) | I2C 0x10 | `uv_enabled` | `Veml6075Driver` |
| lightning_strikes, lightning_distance | AS3935 | I2C 0x03 + IRQ GPIO25 | `lightning_enabled` | `As3935Driver` |
| wind_speed | anemómetro de cazoletas (reed/Hall) | GPIO4, flanco de bajada | `wind_enabled` | `HallAnemometerDriver` |
| wind_direction | veleta de escalera de resistencias, pull-up 10k | ADC GPIO34 | `vane_enabled` | `WindVaneDriver` |
| rainfall | pluviómetro de balancín | GPIO27, flanco de bajada | `rain_enabled` | `RainGaugeDriver` |
| soil_temperature | DS18B20, pull-up 4,7k | 1-Wire GPIO13 | `soil_temperature_enabled` | `Ds18b20Driver` |
| soil_moisture | sonda capacitiva | ADC GPIO35 | `soil_moisture_enabled` | `AnalogSensorDriver` |
| leaf_wetness | rejilla resistiva/capacitiva | ADC GPIO32 | `leaf_wetness_enabled` | `AnalogSensorDriver` |
| solar_irradiance (relativa) | BPW34 + etapa de transimpedancia | ADC GPIO39 | `irradiance_enabled` | `AnalogSensorDriver` |
| soil_water_potential | bloque de yeso + referencia 10k | ADC GPIO33; extremos manejados por GPA0/GPA1 de un MCP23017 en I2C 0x20 con `soil_potential_ac=1` | `soil_potential_enabled`, `soil_potential_ac` | `GypsumAcDriver` (AC) o `AnalogSensorDriver` (DC) |
| battery_voltage | divisor resistivo | ADC GPIO36 | `battery_monitor_enabled` | `AnalogSensorDriver` |
| (reloj) | RTC DS3231 | I2C 0x68 | `rtc_enabled` | `Ds3231Rtc` |
| (archivo) | microSD 16 GB high-endurance | VSPI, CS GPIO15 | `sd_archive_enabled` | `ArchiveManager` + `Esp32SdCard` |
| tvoc | CCS811 (opcional, fuera del BOM del piloto) | I2C 0x5A | `voc_enabled` | `Ccs811Driver` |

Notas que cambian cómo se pueden leer los números:

- **El bloque de yeso** se lee con polaridad alterna cuando `soil_potential_ac=1`. Leído como
  divisor en continua, la corriente atraviesa el bloque siempre en el mismo sentido, lo que lo
  polariza y desplaza la lectura a lo largo de una temporada. Con el expansor, GPA0 maneja el
  extremo de la referencia de 10k y GPA1 el extremo lejano del bloque; cada lectura es una
  conversión en cada sentido y luego ambos extremos en bajo, así la carga neta es cero. Las dos
  conversiones se vuelven a expresar en los milivoltios que habría leído el divisor en continua,
  por lo que `soil_potential_kpa_per_mv` y `soil_potential_offset_kpa` conservan su significado y
  un ajuste hecho en un nodo DC sigue valiendo. Se usa el MCP23017 (pines de dirección a masa)
  porque sus salidas push-pull pueden entregar la corriente del divisor; el lado alto débil de un
  PCF8574 no puede. Una lectura cuyas dos mitades no suman la alimentación se rechaza en vez de
  informarse, porque así se ve un extremo sin manejar.

- El **CO2** sale solo de la celda NDIR. El "eCO2" del CCS811 es una estimación derivada de
  VOC y nunca se publica. La corrección automática de línea base del MH-Z19C se apaga al
  arrancar: la calibración es el procedimiento de co-localización, no un proceso en segundo
  plano.
- **PM**: los dos sensores necesitan 30 s de ventilador antes de su primer frame; las lecturas
  anteriores se reportan como "inicializando" y no se guardan. El PMS5003 reporta sus valores
  atmosféricos, no los CF=1 calibrados para aire de fábrica. Su TX va al GPIO2: usar una placa
  sin LED en ese pin, o quitárselo.
- **UV**: el LTR390 trabaja con ganancia 18 y 20 bits, donde su hoja de datos da 2300 cuentas
  por unidad de índice UV; el VEML6075 usa los coeficientes de Vishay para sensor al aire
  libre. Detrás de una ventana o difusor hay que reajustar cualquiera de los dos.
- **Iluminancia**: el BH1750 trabaja con su tiempo de medición más corto, así llega a unos
  121.000 lx en vez de saturar en 54.612 lx a pleno sol.
- **microSD**: usar una placa de 3,3 V sin conversor de nivel. El conversor de los módulos comunes
  sigue manejando MISO, que comparte con la radio.
- **Viento y lluvia**: `node.example.conf` trae los valores publicados por Misol (2,4 km/h por
  pulso por segundo, 0,3 mm por vuelco). Son un punto de partida; la co-localización los reemplaza.
- **Rayos**: una descarga es una interrupción, contada en el loop (nunca en la ISR). Un
  intervalo sin descargas reporta 0 descargas y *ninguna* distancia; cero significaría "encima".
- La **irradiancia** de un fotodiodo es un índice sin unidad (`rel`), no W/m2.
- **Humedad de suelo / mojado foliar** son porcentajes entre una lectura seca y una húmeda, no
  contenido volumétrico de agua.
- **Lluvia** es lámina por intervalo de muestreo; los totales diarios son sumas en la central.
- **Validación**: los ceros de lluvia, luz, UV, irradiancia, viento y rayos, y una veleta que
  mantiene su rumbo, no se marcan como sensor trabado: son el estado de reposo.

## Circuitos analógicos

Valores de diseño, obtenidos del firmware y de los límites de las piezas. Ninguno se construyó.

### Tensión de batería (GPIO36)

```
batería + --[ fusible ]--[ 100k 1% ]--+--------------- GPIO36
                                      |        |
                                 [ 20k+2k 1% ] [ 100 nF ]
                                      |        |
batería - ----------------------------+--------+------ GND
```

- `V_adc = V_bat * 22 / 122`: con 12,0 V lee 2,16 V, con 14,4 V lee 2,60 V y con 15,0 V lee 2,70 V.
  16,5 V es el límite (2,98 V); por encima el ADC pierde exactitud.
- Dos resistencias al 1 % dejan hasta 1,6 % de error de relación. Se elimina una vez por nodo: se
  mide la batería con el multímetro y se carga `battery_divider_ratio` = `V_bat / V_adc`.
- Consume 0,1 mA de la batería en forma permanente. Aceptación: a menos de 0,1 V del multímetro
  en tres niveles de carga.

### Irradiancia relativa (GPIO39)

```
                    Rf (se elige en banco)
              +-----[    ]-----+
              |     100 nF     |
              +------||--------+
              |                |
  BPW34 K ----+---|-  \        |
                  |    >-------+--[ 1k ]--+-- GPIO39
  BPW34 A --+-----|+  /                   |
            |     LM358 a 3,3 V        [ 100 nF ]
           GND                            |
                                         GND
```

- Modo fotocorriente, sin polarización: `V_out = I_ph * Rf`. A 3,3 V el LM358 llega a unos 1,8 V,
  así que pleno sol se ajusta a 1,3-1,6 V y **una lectura por encima de 1,7 V está saturada y se
  descarta**.
- Elección de Rf: con difusor, cielo despejado y a menos de una hora del mediodía solar. Se empieza
  en 470 ohm y se sube por los valores del kit hasta caer en esa ventana. Todas las estaciones
  usan el mismo valor y el mismo difusor impreso.
- El fotodiodo responde de 400 a 1100 nm y el difusor no tiene respuesta coseno medida: el
  resultado es un **índice, no irradiancia absoluta**. Su unidad es `rel` y no se
  compara con un piranómetro.
- Escala comparable: en la co-localización una estación es la referencia (escala 1). El
  `irradiance_index_per_mv` de cada nodo es el de la referencia por el cociente de ambas salidas,
  promediado entre las 10 y las 15 h en días despejados. El rango del índice es 0-1700. En un nodo con escala menor a
  1 una salida saturada puede quedar dentro del rango: revisar sus milivoltios crudos en banco.
- Validación: al menos tres días despejados, dispersión entre estaciones menor al 10 % en esa
  ventana, lectura nocturna menor a 20 mV y ninguna muestra saturada.

### Mojado de hojas (GPIO32): una placa testigo

La placa de gotas con su módulo LM393 detecta agua entre dos peines de cobre. **No es un sensor de
mojado foliar**: no tiene recubrimiento, ni masa térmica parecida a una hoja, ni calibración de
fábrica. Informa cuán mojada está una placa testigo.

- Conexión: módulo a 3,3 V, salida analógica a GPIO32 por 1k y 100 nF. La salida del comparador
  no se usa. El módulo queda en la caja; afuera va solo la placa.
- Montaje: a 45 grados, mirando al sur (lejos del sol del mediodía), a 30 cm del suelo o a la
  altura del cultivo, a cielo abierto, lejos de la caja y del escudo. Igual en todas las estaciones.
- Calibración: placa seca y placa con película de agua, en `leaf_wetness_dry_mv` y
  `leaf_wetness_wet_mv`.
- Interpretación: lo útil es la **duración por encima de un umbral**, 30 % hasta verificarlo. No
  se deriva riesgo de hongos.
- Validación: 20 observaciones visuales (seco, rocío, llovizna, lluvia) con lectura simultánea; al
  menos 90 % de acuerdo en mojado o seco. Si no se alcanza, el canal se informa solo como
  presencia de lluvia. Limpiar cada mes y cambiar la placa si la lectura en seco deriva más de
  10 %: los peines se corroen porque están siempre alimentados.

### Potencial hídrico del suelo (GPIO33)

El MCP23017 es solo la **llave de excitación**. La medición la hace el ADC1 del ESP32.

```
 MCP23017                                        MCP23017
  GPA0 ----[ 10k 1% ]----+----[ bloque de yeso ]---- GPA1
                         |
                      [ 1k ]
                         |
                      GPIO33 (ADC1 del ESP32)    acá no va capacitor
```

| Paso | GPA0 | GPA1 | Lo que lee el ADC |
|---|---|---|---|
| 1, directo | 3,3 V | 0 V | `Vf = 3,3 * Rb / (Rb + 10k)` |
| 2, inverso | 0 V | 3,3 V | `Vr = 3,3 * 10k / (Rb + 10k)` |
| 3, reposo | 0 V | 0 V | nada: no circula corriente por el bloque |

- Cada paso es una escritura I2C en OLATA seguida de 16 conversiones promediadas. Las dos
  polaridades duran casi lo mismo, así que la carga neta es cercana a cero, no exactamente cero.
- Control: `Vf + Vr` tiene que dar la alimentación con 15 % de tolerancia, o la lectura se rechaza.
- Valor: `mV = (Vf + 3300 - Vr) / 2` y `Rb = 10k * mV / (3300 - mV)`. Después el firmware aplica
  `soil_potential_kpa_per_mv * mV + soil_potential_offset_kpa`.
- Esa recta es una aproximación: el bloque de yeso no es lineal y los artesanales difieren entre
  sí. Hasta ajustar cada bloque, el canal ordena más seco y más húmedo, y **sus kPa no son
  mediciones**.
- Rango útil: `Rb` de 0,5k a 100k (157 a 3000 mV). Fuera de él el ADC no es exacto.
- Validación: cada bloque desde saturado hasta seco al aire, pesando la maceta, con al menos seis
  puntos; a humedad constante la lectura no puede derivar más de 5 % en 24 h.
- Sin MCP23017 (`soil_potential_ac=0`) GPA0 pasa a ser 3,3 V y GPA1 pasa a ser GND. La corriente
  circula en un solo sentido y el bloque se polariza: sirve para ensayos de días, no de una temporada.

## Estado de validación

"Probado por software" quiere decir tests en la PC contra buses simulados y chips simulados. No
dice nada de una placa cableada.

| Parte | Software | En placa | En campo |
|---|---|---|---|
| Drivers de todos los sensores | sí | **no** | **no** |
| Enlace LoRa entre dos radios | chip simulado | **no** | **no** |
| Los cuatro circuitos analógicos de arriba | solo la conversión | **no** | **no** |
| Energía y autonomía | no | **no** | **no** |
| Central en x86 | sí, contenedor ejecutado | no corresponde | **no** |
| **Central en Orange Pi Zero 3 (ARM, 1 GB)** | la imagen declara arm64, **nunca se ejecutó** | **no** | **no** |

La Orange Pi es un riesgo de integración por sí sola. Antes de depender de ella: construir e iniciar
el contenedor en la placa, recibir 24 h de tramas del gateway, no pasar de 700 MB de memoria y
soportar un corte de luz sin perder la base. Si algo de esto falla, la central pasa a una PC x86.

## Mapa de pines (ESP32-WROOM-32)

| GPIO | Uso |
|---|---|
| 4 | pulsos del anemómetro (pull-up interno) |
| 5, 18, 19, 23 | SX1276 NSS, SCK, MISO, MOSI (VSPI) |
| 13 | 1-Wire (DS18B20) |
| 14 | SX1276 RESET |
| 15 | chip select de la microSD |
| 16, 17 | UART2 RX/TX (MH-Z19C) |
| 21, 22 | I2C SDA/SCL, 100 kHz |
| 25 | IRQ del AS3935 |
| 26 | SX1276 DIO0 |
| 27 | pulsos del pluviómetro (pull-up interno) |
| 32, 33, 34, 35, 36, 39 | ADC1: mojado foliar, potencial hídrico, veleta, humedad de suelo, batería, irradiancia |

Las entradas analógicas usan **solo ADC1**. ADC2 se comparte con la radio Wi-Fi y devuelve
errores mientras el Wi-Fi está activo; por eso `Esp32AnalogInput` rechaza cualquier pin fuera
de 32..39. Los GPIO 0, 2 y 12 son pines de arranque y quedan libres. El GPIO15 también lo es, pero solo
elige la salida del log de arranque y se lee en alto, que es también el reposo del chip select de
la SD.

## Módulo LoRa SX1276 - pines que usa el firmware

`main.cpp` construye la radio cuando `lora_enabled=1`. Los pines están en código y no en el
archivo de config a propósito: un juego de pines equivocado no falla ruidosamente, simplemente
no habla con nada.

| Señal | GPIO | Notas |
|---|---|---|
| SCK | 18 | VSPI |
| MISO | 19 | VSPI |
| MOSI | 23 | VSPI |
| NSS | 5 | chip select, activo en bajo |
| RESET | 14 | se mantiene en bajo un instante en `begin()` |
| DIO0 | 26 | TxDone / RxDone |
| DIO1 | sin cablear | el driver consulta los flags de IRQ |
| BUSY | sin cablear | es una señal del SX126x; el SX1276 no la tiene |

El SPI corre a **1 MHz**. Comprar módulos SX1276/RFM95W: las placas con SX1262 (Heltec WiFi
LoRa 32 V3 y similares) necesitan otro driver.

La región sale de `lora_region` como **nombre** (`EU868`, `US915`, `AU915`, `AS923`) y cada
una se traduce a su frecuencia en `kLoRaDefaultsFor`. El valor por defecto es **AU915**, la
banda que corresponde a Uruguay. Una región que este build no reconoce se rechaza y se reporta
como `LORA_REGION_UNKNOWN`; no cae a otra banda. Verificar potencia, ciclo de trabajo y uso de
canales con el regulador nacional (URSEC en Uruguay) antes del despliegue.

Las tramas se firman según `lora_frame_algorithm`: `hmac` (por defecto, con `sync_device_key`)
o `ed25519` (con la semilla de `sync_auth_seed`). Debe coincidir con `device_key_algorithm` en la
central. Un nodo sin el material de clave que su algoritmo necesita registra
`LORA_SIGNING_UNUSABLE` y no arranca el enlace; un nodo nunca provisionado envía tramas sin firma.

LoRa transmite solo mientras el Wi-Fi no está entregando (sin enlace, sin `sync_server_url` o
con la sincronización fallando), y saltea todo lo que el Wi-Fi ya entregó, así un nodo con ambos
usa la radio como respaldo sin gastar tiempo de aire dos veces.

Lo que no está probado: que el cableado sea correcto. `LORA_ENABLED` dice que el periférico SPI
arrancó y que la radio aceptó sus escrituras de configuración, no que el enlace funcione. El
gateway es un puente ESP32 + SX1276 (`pio run -e gateway`) conectado por USB al equipo de la
central, que alimenta a `cauce_server.gateway_runner`; ver DEPLOYMENT.md, sección 2c.

## Intercambio entre nodos (ESP-NOW)

Con `peer_enabled=1` los vecinos en el mismo `peer_channel` guardan copias de los registros de
los demás, así un nodo que se rompe no se lleva su historial. ESP-NOW no autentica nada, por lo
que cada trama va firmada con la semilla Ed25519 del emisor (`sync_auth_seed`) y solo se integra
si el emisor es de confianza y todos sus registros son propios. Un emisor es de confianza si está
en `peer_keys`, o si su anuncio trae una credencial firmada por la CA fijada en `ca_public_key`:
120 bytes que atan su id de nodo a su clave pública hasta un vencimiento, devueltos como
`peer_credential` cuando la central emite el certificado del nodo y cargados en la config del
nodo con ese mismo nombre. Volver a sembrar un nodo pasa a ser emitirle un certificado nuevo, no
editar a cada vecino; una credencial vencida deja de valer en cuanto el reloj es válido.
`tools/provision.py` sigue imprimiendo la línea `peer_keys` de un lote, y una clave listada
siempre gana sobre una avalada. Retirar un nodo en la central envía `revoke_peer` al resto de su
sitio; cada nodo rechaza entonces toda credencial del id retirado que venza hasta la fecha
recibida, guarda esa lista en `/state/peer_revoked` entre reinicios y la descarta cuando ninguna
credencial así puede seguir vigente. Un nodo re-aprovisionado después vuelve a ser de confianza
con su credencial nueva. Con el archivo en microSD activo, los registros que un nodo guarda de sus
vecinos se copian a `/archive/peers-AAAA-MM-DD.csv`, aparte de sus propios archivos, así un
vecino que se rompe deja en una tarjeta una copia de lo que compartió. Cada
ronda (`peer_interval_s`, 60 s) ofrece dos registros propios a cada vecino. Los registros de
vecinos quedan en LittleFS: el nodo que solo los guarda nunca los sincroniza ni los archiva.

## Tiempo

Jerarquía: **NTP > DS3231 > oscilador interno.** Con `rtc_enabled=1` el nodo toma la hora del
DS3231 al arrancar (salvo que su flag de oscilador detenido indique que se quedó sin pila, lo
que se registra como `RTC_TIME_UNTRUSTED`), y le escribe la hora NTP una vez que SNTP reporta
una sincronización completa. Los registros tomados antes de cualquier fuente confiable llevan
`TIME_UNCERTAIN` y se reparan en la central con `time-reconstruct`.

## Energía

La estación piloto funciona con un panel de 20 W, una batería de 12 V 7 Ah y un controlador de
carga de 10 A, con una etapa DC-DC para 5 V (SPS30, MH-Z19C) y 3,3 V. Son valores de partida,
no una autonomía demostrada: decide el balance energético de 14 días de `PILOT_SPEC.md`. El
divisor de batería (`battery_divider_ratio`, 100k/22k por defecto) alimenta `battery_voltage`,
cuyo rango válido por defecto cubre tanto una celda LiPo como una batería de 12 V.

## Lista de materiales (por nodo)

El documento de presupuesto del piloto lleva el BOM con precios (unos USD 290 por estación
completa); esta tabla lista los componentes y el motivo de cada elección.

| Subsistema | Componente | Por qué este |
|---|---|---|
| MCU | ESP32-WROOM-32, 4 MB | el target del firmware (`esp32dev`) |
| Radio | SX1276/RFM95W 915 MHz + antena | coincide con el driver existente |
| T/HR/P | BME280 | sensor de referencia, con driver desde v0 |
| PM | SPS30 | también PM4, y un sensor hecho para uso prolongado a la intemperie; el PMS5003 es la alternativa barata |
| CO2 | MH-Z19C | NDIR, no una estimación |
| UV | LTR390 | índice UV; en producción, a diferencia del VEML6075 discontinuado |
| Luz / irradiancia | BH1750 + BPW34 | lux y un índice relativo son magnitudes distintas |
| Viento / lluvia | anemómetro, veleta y balancín Misol | un kit, validado en el prototipo antes de comprar el resto |
| Suelo | sonda capacitiva, bloque de yeso artesanal, DS18B20 | humedad, succión y temperatura |
| Mojado foliar | sensor de rejilla | |
| Rayos | módulo AS3935 | |
| Reloj / archivo | DS3231, microSD 32 GB de videovigilancia | hora confiable sin red; historial CSV junto a LittleFS |
| Energía | panel 20 W, batería 12 V 7 Ah, controlador de carga PWM, DC-DC, fusible, TVS | |
| Mecánica | caja estanca, escudo de radiación comercial de ABS, mástil | mismo escudo y altura en todos los nodos |

## Almacenamiento

LittleFS en la flash interna es el almacenamiento operativo (unos 7.700 registros en 512 KiB) y la
fuente de toda sincronización. Con `sd_archive_enabled=1` la tarjeta es el historial:
`ArchiveManager` copia los registros de este nodo a `/archive/AAAA-MM-DD.csv` (días UTC; los
registros sin reloj confiable van a `/archive/untimed.csv`) y guarda su avance en
`/archive/watermark` dentro de la tarjeta. Una tarjeta ausente o fallando nunca frena la medición:
`/api/v1/health` muestra `archive_state: degraded`, el archivo reintenta con backoff y se pone al
día desde LittleFS cuando la tarjeta vuelve a funcionar. Los registros que la retención de LittleFS
borró antes de archivarse se cuentan en `archive_gap_records`. Las tarjetas van en FAT32.

## Cableado de referencia (ESP32 DevKit → BME280)

```
ESP32 3V3  → BME280 VCC     (¡chequear que el módulo sea realmente 3.3 V!)
ESP32 GND  → BME280 GND
ESP32 GPIO21 (SDA) → BME280 SDI
ESP32 GPIO22 (SCL) → BME280 SCK
BME280 SDO → GND            (dirección 0x76; a 3V3 = 0x77)
```

Los demás componentes I2C comparten los mismos dos cables; las direcciones no chocan.

## Consideraciones físicas (obligatorias para calidad científica)

- El sensor de T/HR **nunca** a sol directo ni pegado a un muro que irradia calor; 1,5–2,5 m
  de altura anda.
- La pantalla de radiación es obligatoria si querés que los nodos sean comparables siquiera.
  Misma pantalla, misma altura, o no compares.
- El sensor de PM y el MH-Z19C necesitan flujo de aire pero no lluvia: van en el nivel inferior de la
  pantalla, con la entrada hacia abajo.
- Por nodo, anotar: fecha/hora de instalación, altura, orientación, desvío de norte de la
  veleta, profundidad de las sondas de suelo, superficie dominante del entorno (el contexto
  vive en `NodeConfig`).
- Sin certificado metrológico acá: estos números son para análisis comunitario comparativo, no
  meteorología oficial (ver CALIBRATION.md).
