# Electric Wafer Maker Controller (Oblátkovač)

Electric Wafer Maker Controller (Oblátkovač) runs on an Arduino Nano and is built with PlatformIO. It reads a thermistor, accepts input from a rotary encoder, and displays status on an SH1106/SSD1306 monochrome OLED using the U8g2 graphics library.

<img src="3D-models/img/01.jpg" width="600">

## Software

The firmware source is in [Software](Software/) folder.

Build with PlatformIO, see `platformio.ini` for board environments.

### ESP32 + Nano version with web interface

[Software_ESP32](Software_ESP32/) is the newer two-board design: an ESP32-C3 serves a dashboard with an arc thermometer and baking statistics, a settings page and Wi-Fi setup (English and Slovak, light and dark theme, responsive on phones, optional login, firmware upload from the browser, Prometheus metrics), while the Arduino Nano handles the sensor, relay, encoder and OLED display.

Features, screenshots, build instructions, API and safety behavior are documented in [Software_ESP32/README.md](Software_ESP32/README.md).

## Screenshots

All screenshots show made-up sample data.

<img src="Software_ESP32/docs/img/dashboard.jpg" alt="Dashboard with arc thermometer, bake timer, status cards, temperature chart, baking statistics and diagnostics" width="900">

<img src="Software_ESP32/docs/img/dashboard-dark.jpg" alt="Dashboard in the dark theme" width="900">

<img src="Software_ESP32/docs/img/dashboard-mobile.jpg" alt="Dashboard on a phone, light theme" width="280"> <img src="Software_ESP32/docs/img/dashboard-mobile-dark.jpg" alt="Dashboard on a phone, dark theme" width="280">

<img src="Software_ESP32/docs/img/settings.jpg" alt="Settings page with network, login, time, firmware upload, heating and system actions" width="600">

<img src="Software_ESP32/docs/img/wifi.jpg" alt="Wi-Fi setup page with scanned networks" width="600">

<img src="Software_ESP32/docs/img/login.jpg" alt="Login page" width="600">

## Bundled libraries

For reproducible builds this repo includes the following libraries under `Software/lib/`:

- `RotaryEncoder-1.5.3` — rotary encoder handling
- `ThermistorLibrary-1.0.6` — thermistor-to-temperature conversion
- `U8g2` — OLED display graphics
- `button-debounce-0.2.1` — simple button debounce helper

See `Software/lib/README` for details about each bundled library.

## Development tips

- A reversed lid sensor is set with **Lid sensor inverted** on the ESP32's Settings page (it replaces the former `WAFFLE_LID_SENSOR_INVERTED`; if you had set that to 1, switch the setting on after updating). The polarity of the blue Wi-Fi LED is `WAFFLE_WIFI_LED_ACTIVE_HIGH` in `Software_ESP32/include/shared_config.h`. Hold the encoder button for 3 s to show the ESP32 IP address on the OLED.
- If you change pin assignments, update `Software/src/pins.h` and rebuild for your target.
- Use PlatformIO's verbose build (`pio run -v`) to see full compiler/linker output when troubleshooting.
- To add a board environment, edit `platformio.ini` and add matching pin defines in the sketch as needed.

## Hardware

PCB design files are in the [Hardware](Hardware/) folder.

## Enclosure / 3D models

The electronics are housed in a [Z2AW enclosure](https://www.kradex.com.pl/product/enclosures_with_side_panels/z2a?lang=en). 3D-print models are in [3D-models](3D-models/).

## License

Project code is provided as-is. Third-party libraries retain their original licenses — see each library's `LICENSE` file in `Software/lib/`.

## Safety

**Warning:** this project involves mains and high-voltage circuitry. Working on or near high voltage can cause serious injury or death.

- **Disconnect power:** Always remove mains power and verify the circuit is de-energized before touching components.
- **Use PPE:** Wear appropriate personal protective equipment (insulating gloves, eye protection) when testing live systems.
- **Isolation:** Keep a safe distance from exposed conductors; use insulated tools and work on insulated surfaces.
- **Discharge capacitors:** Safely discharge capacitors before servicing; they can hold lethal charge after power removal.
- **One hand rule:** When possible, use the one-hand rule to avoid current passing through the chest.
- **Qualified personnel:** If you are not experienced with mains/high-voltage electronics, seek assistance from a qualified technician or electrician.
- **Work sober and focused:** Never work on high-voltage circuits when tired, impaired, or alone.

Follow local regulations and best practices for electrical safety. The authors are not responsible for damage or injury from misuse.
