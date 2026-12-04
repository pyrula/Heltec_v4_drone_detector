# Narzędzia testowe

Nie są częścią firmware. Służą do sprawdzania modułu z komputera i do wytwarzania sygnałów testowych.

## Rozmowa z modułem po USB

Wymagają firmware w wariancie `usb` (`scripts\build.cmd -Variant usb`, `scripts\flash.cmd -Port COM3 -Variant usb`)
i Pythona z biblioteką `pyserial` – ma ją Python PlatformIO:

```
%USERPROFILE%\.platformio\penv\Scripts\python.exe tools\run_commands.py COM3 "status" "det" "guard"
```

| Plik | Do czego |
|---|---|
| `run_commands.py`, `send_command.py` | wysłanie komend na kanał `NodeCmd` i wypisanie odpowiedzi oraz alertów |
| `reboot_check.py` | komendy, restart modułu, odczekanie, komendy – sprawdzanie, co przetrwało restart |
| `alert_watch.py` | komendy, potem nasłuch wszystkiego, co moduł wyśle |
| `cmd_channel_usb_test.py`, `detector_usb_test.py` | testy sprzętowe kanału komend i silnika skanowania |
| `alert_latency.py`, `detect_latency.py`, `latency_watch.py`, `response_times.py`, `time_commands.py` | pomiary czasów: od nadania do alertu, czasu odpowiedzi, przerw pętli głównej |
| `serial_probe.py`, `enter_bootloader.py` | diagnostyka portu USB i wejście w tryb wgrywania |

Zasady z praktyki: nie wysyłać komend dwoma narzędziami naraz; gdy moduł nie odpowiada, nacisnąć RST.

## Nadajnik testowy (drugi Heltec V4)

`rid_transmitter\` – osobny program (nie MeshCore) nadający sygnały do testów detektora:
Remote ID zmyślonego drona (WiFi, Bluetooth), sieć „drona” bez Remote ID, ramki rozłączeń
o zmyślonej sieci, zalew zmyślonych sieci. Niczego nie nadaje, dopóki nie dostanie `start`,
i sam kończy po zadanym czasie. Opis komend jest na początku `rid_transmitter\src\main.cpp`.

```
scripts\setup.cmd                                   (MeshCore: definicja płytki)
powershell -ExecutionPolicy Bypass -File tools\fetch_opendroneid.ps1
pio run -d tools\rid_transmitter
```

Wgranie na płytkę, na której nadajnik już jest:
`scripts\flash.cmd -Port COM5 -File tools\rid_transmitter\.pio\build\heltec_v4_rid_transmitter\firmware.bin`

Pierwsze wgranie na inną płytkę wymaga też bootloadera i tablicy partycji (pliki z tego samego
folderu `.pio\build\heltec_v4_rid_transmitter\`; `boot_app0.bin` jest w
`%USERPROFILE%\.platformio\packages\framework-arduinoespressif32\tools\partitions\`):

```
python scripts\esptool_s3.py --chip esp32s3 --port COM5 write_flash 0x0 bootloader.bin 0x8000 partitions.bin 0xe000 boot_app0.bin 0x10000 firmware.bin
```

Sterowanie: `rid_tx.py COM5 "set flood on" "start 20"`, dłuższe nadawanie: `rid_tx_long.py`.

## Bluetooth z komputera

`ble_scan.py` (czy moduł jest widoczny po Bluetooth), `ble_rid_transmitter.py` (Remote ID nadawane
z komputera), `ble_rid_publish_probe.py`. Potrzebują biblioteki `bleak`:

```
python -m venv tools\.venv
tools\.venv\Scripts\pip install -r tools\requirements.txt
tools\.venv\Scripts\python tools\ble_scan.py
```

## Pozostałe

| Plik | Do czego |
|---|---|
| `hotspot.ps1` | punkt dostępu WiFi z komputera – sieć testowa (wymaganie G-51) |
| `rid_vectors\` | wektory testowe Remote ID wytwarzane implementacją wzorcową (`make_vectors.sh`, w WSL) |
| `analysis\strict_warnings.sh` | kompilacja z ostrym zestawem ostrzeżeń |
| `analysis\stack_and_sizes.sh` | zużycie stosu funkcji i rozmiary struktur |
| `analysis\fuzz\run_fuzz.sh` | długi test losowy całego modułu |
| `analysis\fuzz\run_coverage.sh` | pokrycie kodu testami |
| `analysis\check_tools.sh` | jakie narzędzia analizy są w tym WSL |

Skrypty `.sh` uruchamia się w WSL albo na Linuksie, z dowolnego folderu.
