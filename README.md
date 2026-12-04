# Heltec V4 – detektor dronów i ataków WiFi dla MeshCore

Moduł rozszerzający oficjalny firmware **MeshCore companion** na płytce **Heltec V4** (ESP32-S3).
Moduł działa dalej jak zwykły companion z oficjalną aplikacją MeshCore, a dodatkowo:

- ma **kanał komend** `NodeCmd` – zwykły kanał w aplikacji, na którym pisze się komendy i dostaje
  odpowiedzi oraz alerty (aplikacja pozostaje bez zmian);
- **wykrywa drony**: Remote ID nadawane po WiFi i Bluetooth oraz sieci WiFi wyglądające na drona;
- **wykrywa ataki na WiFi**: zalew ramek rozłączających urządzenia, zalew fałszywych sieci.

Moduł wyłącznie nasłuchuje – niczego nie nadaje w WiFi ani Bluetooth.

## Zależność: MeshCore

Ten projekt **nie zawiera** kodu MeshCore. Firmware powstaje z dwóch części:

| Część | Skąd |
|---|---|
| MeshCore, wydanie `companion-v1.19.0` | pobierane przez `scripts\setup.cmd` do folderu `meshcore\` (poza repozytorium) |
| Moduł detektora | ten projekt, folder `firmware\` |

Wersja MeshCore jest przypięta w `firmware\meshcore\VERSION`. Styk obu części to mała łatka
(23 linie w dwóch plikach MeshCore) i jeden plik konfiguracji budowania. Szczegóły i droga ręczna:
[docs/integracja_meshcore.md](docs/integracja_meshcore.md).

## Szybki start (Windows)

Potrzebne: [Git](https://git-scm.com/download/win) i
[PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/).

```
scripts\build.cmd
scripts\flash.cmd -Port COM3
```

- `build` pobiera MeshCore (za pierwszym razem), łączy z nim moduł i buduje firmware. Wynik trafia
  do folderu `build\`.
- `flash` wgrywa wersję Bluetooth na moduł podłączony przez USB. Ustawienia, kontakty i kanały
  modułu zostają.

| Skrypt | Co robi |
|---|---|
| `scripts\setup.cmd` | pobiera MeshCore w przypiętej wersji, nakłada łatkę, instaluje konfigurację budowania; można uruchamiać wielokrotnie |
| `scripts\build.cmd [-Variant ble\|usb\|both] [-Clean]` | buduje firmware (najpierw sam wywołuje `setup`) |
| `scripts\flash.cmd -Port COMx [-Variant ble\|usb] [-Full]` | wgrywa firmware; `-Full` dla płytki bez MeshCore |
| `scripts\test.cmd [-Filter 'Guard*']` | testy jednostkowe na PC (wymaga WSL z `g++` i `git`) |

Warianty: `ble` – aplikacja łączy się przez Bluetooth (do normalnego użycia), `usb` – przez kabel
USB (do testów z komputera).

Na Linuksie i macOS: kroki ręczne z instrukcji integracji oraz `bash scripts/run_tests.sh`.

## Układ projektu

| Folder | Zawartość |
|---|---|
| `firmware\src\` | kod modułu: `cmd_channel\` (kanał komend), `detector\` (drony), `guard\` (ataki WiFi) |
| `firmware\test\` | testy jednostkowe, uruchamiane na PC bez MeshCore i bez sprzętu |
| `firmware\meshcore\` | styk z MeshCore: przypięta wersja, łatka, plik środowisk PlatformIO |
| `scripts\` | przygotowanie, budowanie, wgrywanie, testy |
| `tools\` | narzędzia testowe: rozmowa z modułem po USB, nadajnik testowy na drugim Heltecu, analiza kodu |
| `docs\` | wymagania i stan projektu, instrukcja integracji z MeshCore |
| `meshcore\`, `third_party\`, `build\` | pobierane lub tworzone przez skrypty, poza repozytorium |

## Komendy modułu

Wpisywane w aplikacji MeshCore na kanale `NodeCmd` (kanał pojawia się sam po pierwszym uruchomieniu).

| Komenda | Działanie |
|---|---|
| `help` | lista komend |
| `ping`, `status` | sprawdzenie kanału; bateria, radio, liczniki, pamięć |
| `testalert [s]` | próbny alert po zadanym czasie |
| `det`, `det on\|off` | stan i włączanie wykrywania dronów |
| `det list [n]`, `det log [all\|clear]` | drony słyszane teraz; wcześniejsze wykrycia |
| `det autostart on\|off`, `det update <s>\|off` | start po restarcie; odstęp aktualizacji o dronie |
| `det possible on\|off`, `det ignore [n\|clear]` | sieci wyglądające na drona; lista pomijanych |
| `det selftest` | sprawdzenie dekodera i alertu |
| `guard`, `guard on\|off` | stan i włączanie wykrywania ataków WiFi |
| `guard list` | ataki trwające teraz |
| `guard autostart on\|off` | start po restarcie |

Pełny opis działania, wymagań i znanych ograniczeń: [docs/wymagania.md](docs/wymagania.md).

## Stan

Projekt w budowie. Co jest gotowe, a co planowane – tabela „Stan projektu” na początku
[docs/wymagania.md](docs/wymagania.md).

## Licencja

[MIT](LICENSE). MeshCore, z którym moduł jest budowany, ma własną licencję (również MIT) i nie jest
częścią tego repozytorium.
