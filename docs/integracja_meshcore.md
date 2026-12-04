# Integracja modułu z MeshCore

Jak z tego projektu i z oficjalnego MeshCore zbudować firmware companion dla Heltec V4
z wbudowanym modułem detektora, i jak je wgrać.

## 1. Jak to jest połączone

Moduł jest osobnym projektem. MeshCore jest jego zależnością: pobiera się go w konkretnej wersji
i niczego z tego projektu do niego nie kopiuje poza dwiema rzeczami opisanymi niżej.

| Element | Gdzie w tym projekcie | Co robi |
|---|---|---|
| Przypięta wersja MeshCore | `firmware\meshcore\VERSION` | adres repozytorium, znacznik wydania (`companion-v1.19.0`) i jego commit |
| Łatka | `firmware\meshcore\hooks.patch` | 23 linie w `examples/companion_radio/MyMesh.cpp` i `MyMesh.h`: trzy miejsca, w których companion woła moduł |
| Środowiska PlatformIO | `firmware\meshcore\variants\heltec_v4_detector\platformio.ini` | definicje budowania; trafia do `variants\` w MeshCore, bo MeshCore sam wczytuje każdy `variants\*\platformio.ini` |
| Kod modułu | `firmware\src\` | **zostaje na miejscu**; plik środowisk wskazuje go ścieżką względną (`module_dir`) |

Cała łatka jest objęta `#ifdef WITH_CMD_CHANNEL`, więc pozostałe firmware MeshCore (repeater,
zwykły companion) budują się z tego samego drzewa bez zmian.

Środowiska budowania:

| Środowisko | Zawartość |
|---|---|
| `heltec_v4_companion_radio_ble_det` | companion Bluetooth + kanał komend + detektor + guard – **firmware projektu** |
| `heltec_v4_companion_radio_usb_det` | to samo z aplikacją po kablu USB – do testów z komputera |
| `heltec_v4_companion_radio_ble_cmd`, `…_usb_cmd` | sam kanał komend, bez detektora |

## 2. Droga automatyczna (Windows)

Wymagania: [Git](https://git-scm.com/download/win),
[PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/) (polecenie `pio`).

```
scripts\setup.cmd
scripts\build.cmd
scripts\flash.cmd -Port COM3
```

1. **`setup`** klonuje MeshCore `companion-v1.19.0` do folderu `meshcore\` w tym projekcie,
   sprawdza, że to dokładnie przypięty commit, nakłada łatkę i instaluje plik środowisk. Można je
   uruchamiać dowolnie często – to, co już jest na miejscu, zostaje.
2. **`build`** wywołuje `setup`, a potem PlatformIO. Wynik w folderze `build\`:
   - `heltec_v4_detector_ble.bin`, `heltec_v4_detector_usb.bin` – sama aplikacja,
   - `heltec_v4_detector_ble_full.bin`, `…_usb_full.bin` – pełny obraz (bootloader, tablica
     partycji, aplikacja).

   Pierwsze budowanie pobiera biblioteki i trwa kilka minut na wariant; następne kilkanaście sekund.
   `-Variant ble` albo `-Variant usb` buduje jeden wariant, `-Clean` buduje od zera.
3. **`flash`** – patrz rozdział 5.

Pliki `.cmd` uruchamiają skrypty `.ps1` o tej samej nazwie; są po to, żeby nie trzeba było zmieniać
ustawień PowerShella (Windows domyślnie nie pozwala uruchamiać plików `.ps1`).

MeshCore w innym miejscu niż `meshcore\`: `scripts\setup.cmd -MeshCorePath D:\gdzies\MeshCore`
(i ten sam parametr przy `build`). Klon musi być na tym samym dysku co projekt.

## 3. Droga ręczna (dowolny system)

To samo, co robią skrypty. Polecenia wpisywane w folderze projektu. Sprawdzone na Windows;
na Linuksie i macOS nie było próbowane (ścieżki w pliku środowisk są względne i zapisane
z ukośnikami, więc nie powinny wymagać zmian).

```
git clone --depth 1 --branch companion-v1.19.0 https://github.com/meshcore-dev/MeshCore.git meshcore
git -C meshcore apply ../firmware/meshcore/hooks.patch
```

Skopiuj folder `firmware/meshcore/variants/heltec_v4_detector` do `meshcore/variants/`:

```
cp -r firmware/meshcore/variants/heltec_v4_detector meshcore/variants/
```

Zbuduj:

```
pio run -d meshcore -e heltec_v4_companion_radio_ble_det
```

Wynik: `meshcore/.pio/build/heltec_v4_companion_radio_ble_det/firmware.bin`. Pełny obraz
(`firmware-merged.bin` w tym samym folderze) robi dodatkowo:

```
pio run -d meshcore -e heltec_v4_companion_radio_ble_det -t mergebin
```

Jeśli MeshCore leży gdzie indziej niż w `meshcore/` w tym projekcie, w skopiowanym pliku
`meshcore/variants/heltec_v4_detector/platformio.ini` popraw jedną linię – ścieżkę do
`firmware/src` liczoną **od folderu MeshCore**:

```ini
[detector]
module_dir = ../firmware/src
```

## 4. Co zmienia łatka

Trzy wywołania w `MyMesh.cpp` i deklaracje w `MyMesh.h`. Gdyby łatka nie pasowała do nowej wersji
MeshCore, można je nanieść ręcznie:

| Miejsce w `MyMesh.cpp` | Dodane | Po co |
|---|---|---|
| `MyMesh::begin()`, po `_store->loadChannels(this);` | `setupCmdChannel();` | utworzenie lub odnalezienie kanału `NodeCmd`, start modułów |
| `MyMesh::handleCmdFrame()`, wysyłanie tekstu na kanał, gałąź po sprawdzeniu `txt_type` | `else if (interceptCmdChannelMsg(channel_idx, text, len - i)) { writeOKFrame(); }` | tekst wpisany na kanale komend jest wykonywany lokalnie i **nie jest nadawany** przez radio |
| `MyMesh::loop()`, po obsłudze CLI | `loopCmdChannel();` | praca modułów w pętli głównej |

W `MyMesh.h` dochodzą deklaracje tych funkcji oraz `deliverCmdChannelText()` i
`getOfflineQueueLen()`. Ich treść jest w `firmware\src\cmd_channel\MyMeshCmdChannel.cpp` – to jedyny
plik modułu, który sięga do wnętrza MeshCore (drugi, `SystemModule.cpp`, czyta z niego dane do
komendy `status`; `detector\DetectorSetup.cpp` bierze pozycję i zegar modułu).

## 5. Wgrywanie na Helteca

Moduł podłączony kablem USB; numer portu widać w Menedżerze urządzeń (np. `COM3`).

| Sytuacja | Polecenie | Co się dzieje |
|---|---|---|
| Moduł ma już MeshCore (aktualizacja) | `scripts\flash.cmd -Port COM3` | zapis samej aplikacji pod adres `0x10000`; ustawienia, kontakty, kanały i dane detektora zostają |
| Płytka z innym firmware albo pusta | `scripts\flash.cmd -Port COM3 -Full` | zapis pełnego obrazu od adresu `0`: bootloader, tablica partycji, aplikacja |
| Wariant USB zamiast Bluetooth | dodać `-Variant usb` | |
| Własny plik | dodać `-File sciezka\do\pliku.bin` | |

Uwagi praktyczne:

- **`-Full` nie służy do aktualizacji.** Pełny obraz nadpisuje także mały obszar ustawień układu
  (NVS, adresy `0x9000`–`0xDFFF`), w którym są m.in. sparowania Bluetooth – po takim wgraniu telefon
  trzeba sparować od nowa. System plików z danymi MeshCore (tożsamość, kontakty, kanały) nie jest
  zapisywany. Po innym firmware warto dodatkowo wyczyścić całą pamięć (`erase_flash` w esptool),
  bo jego dane w systemie plików nic dla MeshCore nie znaczą.
- `-Full` nie było próbowane na sprzęcie (sprawdzone porównaniem: bootloader i tablica partycji
  w obrazie są bajt w bajt takie same jak na działającym module, aplikacja ta sama co w zwykłym pliku).
- Po wgraniu moduł restartuje się sam. Jeśli nie odpowiada, **naciśnij raz RST** – bywa to potrzebne.
- Jeśli wgrywanie nie może się zacząć: przytrzymaj PRG (BOOT), naciśnij RST, puść PRG i uruchom
  polecenie ponownie.
- Skrypt używa `scripts\esptool_s3.py`. To esptool z PlatformIO z poprawką dla wbudowanego portu USB
  układu ESP32-S3: bez niej układ potrafi zrestartować się w połowie wgrywania.

Ręcznie (to samo, co robi skrypt):

```
python scripts/esptool_s3.py --chip esp32s3 --port COM3 --baud 460800 --before default_reset --after hard_reset write_flash 0x10000 build/heltec_v4_detector_ble.bin
```

gdzie `python` to Python PlatformIO (`~/.platformio/penv/Scripts/python.exe` na Windows).

## 6. Po wgraniu

1. Połącz się aplikacją MeshCore jak ze zwykłym companionem.
2. Na liście kanałów jest `NodeCmd`. Napisz na nim `help`.
3. `det on` i `guard on` włączają wykrywanie; `det autostart on` i `guard autostart on` sprawiają,
   że rusza samo po restarcie.

## 7. Testy na PC

Kod modułu poza trzema plikami sklejającymi go ze sprzętem i z MeshCore nie zależy od niczego, więc
testy nie potrzebują ani MeshCore, ani modułu:

```
scripts\test.cmd                    (Windows, przez WSL)
bash scripts/run_tests.sh           (Linux, macOS, WSL)
```

Potrzebne `g++` i `git` (w WSL: `sudo apt install g++ git`). Biblioteka googletest pobiera się sama
do `third_party\`. Lista plików kompilowanych na PC: `firmware\host_sources.txt`.

Dodatkowe sprawdzenia: `tools\analysis\strict_warnings.sh` (ostre ostrzeżenia kompilatora),
`tools\analysis\fuzz\run_fuzz.sh` (długi test losowy), `tools\analysis\fuzz\run_coverage.sh`
(pokrycie testami).

## 8. Przejście na nowszą wersję MeshCore

1. W `firmware\meshcore\VERSION` wpisz nowy znacznik i jego commit
   (`git ls-remote https://github.com/meshcore-dev/MeshCore.git <znacznik>^{}` pokazuje commit).
2. `scripts\setup.cmd` – przełącza klon `meshcore\` na tę wersję i próbuje nałożyć łatkę.
3. Jeśli łatka nie pasuje: nanieś trzy wywołania ręcznie (rozdział 4) i zapisz nową łatkę:

   ```
   git -C meshcore diff -- examples/companion_radio/MyMesh.cpp examples/companion_radio/MyMesh.h > firmware/meshcore/hooks.patch
   ```

   (plik musi mieć uniksowe końce linii; w PowerShellu zamiast `>` użyj `cmd /c "git ... > ..."`).
4. `scripts\build.cmd -Clean`, `scripts\test.cmd`, wgranie i próba na module.
5. Commit: `VERSION`, ewentualnie `hooks.patch` i poprawki kodu modułu.

## 9. Gdy coś nie działa

| Objaw | Przyczyna i wyjście |
|---|---|
| `setup`: „hooks.patch does not fit this MeshCore” | pliki `MyMesh.cpp`/`MyMesh.h` w klonie zostały zmienione albo to inna wersja MeshCore. `git -C meshcore checkout -- examples/companion_radio` cofa zmiany; potem ponownie `setup` |
| `setup`: „is at another version and has changes of its own” | w klonie są własne zmiany. Zachowaj je albo uruchom `scripts\setup.cmd -Force` |
| `build`: nie znajduje `MyMesh.h` albo plików modułu | zła ścieżka `module_dir` w `meshcore\variants\heltec_v4_detector\platformio.ini`; `setup` wpisuje ją na nowo |
| `flash`: „does not exist” | najpierw `scripts\build.cmd` |
| Po wgraniu brak portu albo brak odpowiedzi | naciśnij RST |
| `test`: brak `g++` albo `git` | w WSL: `sudo apt install g++ git` |
