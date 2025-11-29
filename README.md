# ESP32-C6 Zigbee Temperature/Humidity Sensor with Contact Sensor

A Zigbee router device for Home Assistant that reports DHT11 temperature/humidity and contact sensor state.

## Hardware

- **ESP32-C6-DevKitC-1 v1.2**
- **DHT11 module** (3-pin version with built-in pull-up resistor)
- **Contact/door sensor** (magnetic reed switch or similar)

## Wiring

### DHT11 (3-pin module)
| DHT11 Pin | ESP32-C6 Pin |
|-----------|--------------|
| VCC       | 3.3V         |
| DATA      | GPIO 3       |
| GND       | GND          |

**Important:** Do NOT add an external pull-up resistor if using a 3-pin DHT11 module - it has one built in. Adding another can cause communication failures.

### Contact Sensor
| Sensor    | ESP32-C6 Pin |
|-----------|--------------|
| One wire  | GPIO 4       |
| Other wire| GND          |

## Build and Flash

```bash
# Set target (first time only)
idf.py set-target esp32c6

# Build, flash, and monitor
idf.py build flash monitor
```

## ESP32-C6 + DHT11 Troubleshooting Notes

After extensive debugging, here are the key findings for getting DHT11 working on ESP32-C6:

### Working Configuration
- **GPIO 3** - Confirmed working
- **3.3V power** - Not 5V
- **No external resistor** - Module has built-in pull-up
- **3+ second delay** between reads

### GPIOs That Work (can pull low)
- GPIO 2, 3, 4, 9, 10, 11, 14

### GPIOs That Don't Work
- GPIO 5, 6, 7 - Used by SPI flash
- GPIO 18-23 - USB-JTAG or internal connections

### Common Failure Modes

| Error | Meaning | Fix |
|-------|---------|-----|
| Phase B timeout | DHT11 not responding | Check wiring, try GPIO 3 |
| Phase C timeout | Pull-up issue | Remove external resistor if using module |
| `during_low=1` | GPIO can't pull low | Use different GPIO (2,3,4,9,10,11,14) |

### Why ESP32-C6 is Tricky
- Weaker GPIO drive (~10-15mA vs 40mA on ESP8266)
- RISC-V architecture has different timing
- Many GPIOs are used internally

## Zigbee

- Device Type: Router (ZCZR)
- Channel: 15
- Endpoint: 10

### Clusters
- Basic
- Identify
- Temperature Measurement (reports in 0.01°C units)
- Relative Humidity Measurement (reports in 0.01% units)
- IAS Zone (contact switch)

## Files

```
HA_ultimate_chicky/
├── main/
│   ├── main.c              # Main application
│   ├── idf_component.yml   # Component dependencies
│   └── CMakeLists.txt
├── components/
│   └── dht/
│       ├── dht.c           # DHT11 driver (ESP32-C6 optimized)
│       ├── dht.h
│       └── CMakeLists.txt
├── sdkconfig.defaults      # Zigbee router config
└── CMakeLists.txt
```

## Home Assistant

The device will appear in Home Assistant via ZHA or Zigbee2MQTT as:
- Temperature sensor (displays in your configured unit - F or C)
- Humidity sensor
- Binary sensor (contact/door)

Temperature is sent to Zigbee in Celsius; Home Assistant handles the F/C conversion based on your display preferences.
