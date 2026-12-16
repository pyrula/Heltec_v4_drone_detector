# Instrukcja użytkownika

Dla właściciela Helteca V4, na którym działa już MeshCore z tym modułem (wersja 0.7.0). Jak
zbudować i wgrać firmware, opisuje [README](../README.md) (po angielsku); jak moduł działa w
środku, ze wszystkimi ograniczeniami i pomiarami – [wymagania](requirements.md) (po angielsku).
English version: [user_manual.md](user_manual.md).

Komendy i komunikaty urządzenia są po angielsku i tak są tu przytoczone.

1. [Co robi urządzenie](#1-co-robi-urządzenie)
2. [Pierwsze kroki](#2-pierwsze-kroki)
3. [Wykrywanie dronów](#3-wykrywanie-dronów)
4. [Wykrywanie ataków na WiFi](#4-wykrywanie-ataków-na-wifi)
5. [Jednostka detektora (opcja)](#5-jednostka-detektora-opcja)
6. [Oszczędzanie baterii](#6-oszczędzanie-baterii)
7. [Raport status](#7-raport-status)
8. [Po restarcie](#8-po-restarcie)
9. [Gdy coś jest nie tak](#9-gdy-coś-jest-nie-tak)
10. [Wszystkie komendy](#10-wszystkie-komendy)

## 1. Co robi urządzenie

Płytka pozostaje tym, czym była: companionem MeshCore, który współpracuje z aplikacją MeshCore w
telefonie. Moduł dodaje dwóch strażników korzystających z radia WiFi i Bluetooth płytki, którego
sam MeshCore nie potrzebuje:

- **`det` – wykrywanie dronów.** Nasłuchuje Remote ID nadawanego przez drony (identyfikator,
  pozycja, wysokość, pozycja pilota) oraz sieci WiFi typowych dla dronów.
- **`guard` – wykrywanie ataków na WiFi.** Rozpoznaje wymuszone rozłączanie urządzeń, zalew
  fałszywych sieci, nadajniki „karma”, znane narzędzia ataku i podszywanie się pod sieć wybraną do
  pilnowania.

Oba tylko słuchają: moduł nigdy nie nadaje w WiFi i nie wysyła zapytań skanowania Bluetooth. Oba
działają bez telefonu: to, co znajdą, czeka w kolejce wiadomości i pokazuje się na ekranie płytki.

Opcjonalna druga płytka, **jednostka detektora**, dodaje pasmo 5 GHz (rozdział 5).

Czego urządzenie nie potrafi:

| Nie wykrywa | Dlaczego |
|---|---|
| Dronów nadających Remote ID tylko w paśmie 5 GHz | własne radio płytki pracuje w 2,4 GHz: wykrywane tylko z jednostką detektora (rozdział 5) |
| Dronów nadających Remote ID tylko przez Bluetooth 5 Long Range | odbierany jest tylko Bluetooth 4 |
| Dronów bez Remote ID z własnym łączem radiowym (DJI OcuSync, FPV, ELRS) | układ WiFi/Bluetooth nie odbiera takich sygnałów |
| Ataków na sieci 5 GHz | wykrywane tylko z jednostką detektora (rozdział 5) |
| Biernego podsłuchu, zagłuszania | nie ma czego usłyszeć w ramkach WiFi |

Odbiór sprawdzono nadajnikiem testowym i ramkami wzorcowymi, nie prawdziwym dronem ani
prawdziwym narzędziem ataku. Zasięg nie został zmierzony.

## 2. Pierwsze kroki

### Kanał komend

Po pierwszym uruchomieniu z tym firmware w aplikacji pojawia się kanał **`NodeCmd`**, obok
pozostałych kanałów. To prywatna linia między aplikacją a własną płytką:

- To, co tam wpiszesz, jest wykonywane jako komenda. **Nie** jest nadawane przez LoRa.
- Odpowiedzi i alerty przychodzą na ten sam kanał, od nadawcy `node`.
- Komendy są przyjmowane tylko z połączonej aplikacji właściciela, nigdy z radia.
- Wielkość liter nie ma znaczenia, a `/` lub `!` na początku jest dozwolone: `det on`, `Det On` i
  `/det on` znaczą to samo.

Na próbę:

```
> ping
node: pong
> help
node: Commands:
      help - this list
      ping - check the channel
      ...
```

`testalert` wysyła próbny alert po 10 s (`testalert 30`: po 30 s). Rozłącz w tym czasie
aplikację, żeby zobaczyć, jak alert pokazuje się na ekranie płytki i czeka na telefon.

### Dokąd trafiają alerty

| Telefon jest | Co dzieje się z alertem |
|---|---|
| połączony | przychodzi od razu na `NodeCmd` |
| rozłączony | pokazuje się na ekranie płytki i czeka w kolejce wiadomości MeshCore; aplikacja pobierze go przy następnym połączeniu |

Na minutę wychodzi najwyżej 6 alertów, łącznie o dronach i atakach, żeby ruchliwe miejsce nie
zapchało kolejki. Nic nie przepada: to, co się nie zmieściło, wychodzi chwilę później.

### Rozsądne ustawienia na początek

```
> det autostart on
> guard autostart on
> det on
> guard on
```

Z autostartem oba strażniki ruszają same po każdym restarcie (kilka sekund po płytce). Bez niego
po restarcie są wyłączone: ciągły nasłuch kosztuje prąd.

Ustaw pozycję płytki w aplikacji (albo pozwól ją znaleźć GPS-owi): alerty o dronach podają wtedy
odległość i kierunek.

### Strefa czasowa

Zegar płytki prowadzi czas UTC (tak ustawia go aplikacja i GPS); dzienniki i liczniki pokazują
czasy w strefie ustawionej tutaj. Domyślnie jest to UTC.

| Komenda | Skutek |
|---|---|
| `time zone` | strefa i bieżący czas lokalny |
| `time zone eu +1` | UTC+1 z czasem letnim jak w UE (UTC+2 od ostatniej niedzieli marca do ostatniej niedzieli października): Polska i większość Europy Środkowej |
| `time zone +2`, `time zone -3:30` | stałe przesunięcie |
| `time zone utc` | powrót do UTC |

```
> time zone eu +1
node: Time zone set to UTC+1 with EU summer time: now 2026-12-16 19:43 (UTC+1)
```

Strefa jest zapisywana i przetrwa restart. Zmienia się tylko sposób wyświetlania: dzienniki
przechowują UTC, więc także starsze wpisy pokażą się w nowej strefie.

## 3. Wykrywanie dronów

### Włączanie

| Komenda | Skutek |
|---|---|
| `det on`, `det off` | rozpoczęcie i zakończenie nasłuchu |
| `det autostart on` / `off` | samoczynny start po restarcie (domyślnie: wyłączony) |
| `det` | stan |
| `det stats` | liczniki, także przy wyłączonym wykrywaniu |
| `det stats reset` | wyzerowanie liczników |

```
> det
node: detect ON, autostart on, running 2h 10m
      counting since 2026-12-14 18:02 UTC, detecting 1d 21h
      wifi: 1451260 frames, 921200 beacons, 9/s
      ble: 2187780 adverts, 18/s
      rid: 0 decoded, 0 rejected
      now: 0 drones | alerts: 0
      queue: peak 3 of 256
```

- `running`: od `det on` albo od ostatniego startu.
- `counting since … UTC, detecting …`: liczniki poniżej trwają mimo restartów, zaników zasilania
  i przechodzenia pracy na jednostkę detektora; zeruje je tylko `det stats reset`. `detecting` to
  czas, przez który od tamtej chwili wykrywanie było włączone. Czas jest pokazany w strefie
  ustawionej komendą `time zone` (rozdział 2), z jej przesunięciem. Liczenie rozpoczęte przy nieustawionym zegarze
  pokazuje `counting for … (clock not set)` i dostaje datę, gdy zegar zostanie ustawiony (z
  telefonu albo GPS); rozpoczęte we wcześniejszej pracy bez zegara pokazuje
  `counting since before …`.
- `wifi`, `ble`: ile odebrano i przejrzano; liczba na sekundę dotyczy chwili obecnej. Rosnące
  liczby oznaczają, że radio słyszy.
- `rid`: odczytane komunikaty Remote ID i komunikaty odrzucone jako uszkodzone.
- `now`: drony śledzone w tej chwili; `alerts`: wysłane alerty.

Liczniki trafiają do pamięci flash co 5 minut przy włączonym wykrywaniu oraz przy jego
wyłączeniu; z jednostką detektora jednostka przekazuje je Heltecowi co 10 s. Zanik zasilania
całego urządzenia może kosztować ostatnie 5 minut liczenia.

### Dron z Remote ID

```
node: DRONE 1581F5FJD239N00A (RID WiFi+BLE) rssi -71
      drone 52.22970,21.01220 height 84 m, 6.0 m/s
      310 m NE (42°) of you | pilot 450 m N (355°)
```

| Część | Znaczenie |
|---|---|
| `1581F5FJD239N00A` | identyfikator nadawany przez drona (numer seryjny albo rejestracyjny). `noID-…` z fragmentem adresu: identyfikator nie został jeszcze usłyszany |
| `RID WiFi+BLE` | jak go usłyszano: `WiFi`, `BLE` albo oba |
| `rssi -71` | siła sygnału w dBm; bliżej zera znaczy silniej. −40 to bardzo blisko, −90 to granica odbioru |
| `drone …, height …, … m/s` | pozycja, wysokość nad miejscem startu i prędkość – tak, jak podaje je dron |
| `310 m NE (42°) of you` | odległość i kierunek od płytki do drona: strona świata i azymut (0° północ, zgodnie z ruchem wskazówek zegara). Podawane, gdy płytka zna własną pozycję |
| `pilot …` albo `takeoff …` | to samo dla pilota albo dla miejsca startu – zależnie od tego, co dron nadaje |

Dane są tym, co dron sam o sobie deklaruje; mogą być fałszywe. Siła sygnału to własny pomiar
płytki.

Dopóki dron jest słyszany, raz na minutę przychodzi krótka aktualizacja, a po jego zniknięciu
(90 s bez sygnału) – informacja o tym:

```
node: DRONE 1581F5FJD239N00A: 180 m E (93°), height 60 m, rssi -64
node: DRONE 1581F5FJD239N00A lost after 4m 10s, closest 120 m
```

`det update 120` zmienia odstęp aktualizacji (10–3600 s), `det update off` je wyłącza; pierwszy
alert i informacja „lost” przychodzą zawsze.

### Możliwy dron

Niektóre drony nie mają Remote ID, ale są sterowane przez WiFi. Moduł zna nazwy sieci i
producentów takich modeli (DJI, Ryze Tello, Parrot, Skydio, 3DR, zabawki z kamerą):

```
node: POSSIBLE DRONE: WiFi "TELLO-5A3F21" (DJI Tello) rssi -58
node: POSSIBLE DRONE: hidden WiFi 60:60:1F:12:34:56 (maker DJI) rssi -70
node: POSSIBLE DRONE "TELLO-5A3F21": rssi -52 (was -58), 2m 05s
node: POSSIBLE DRONE "TELLO-5A3F21" lost after 49s, strongest rssi -50
```

„Możliwy”, bo pasuje każde urządzenie takiego producenta i każda sieć nazwana jak dron. Pozycji
nie ma: rosnąca siła sygnału to jedyna wskazówka, że się zbliża.

- `det possible off` wyłącza te alerty (nie wpływa na Remote ID).
- Stałe źródło fałszywych alertów, np. kamera sąsiada od producenta dronów: znajdź jej numer na
  `det list`, potem `det ignore <numer>`. `det ignore` pokazuje ignorowane (do 8),
  `det ignore clear` czyści listę.

### Listy

```
> det list
node: 1. 1581F5FJD239N00A 180 m E (93°), height 60 m, rssi -64, 2s ago
      2. possible "TELLO-5A3F21" (DJI Tello) rssi -58, 5s ago
> det list 1
node: 1581F5FJD239N00A multirotor, airborne
      RID WiFi+BLE ch 6, rssi -64, tracked 3m 12s, last 2s ago
      drone 52.22970,21.01220 height 60 m, 6.0 m/s, 93 deg
      pilot 52.22850,21.01100
      180 m E (93°) of you | pilot 450 m N (355°)
      operator FRA-OP-1234567
```

`det list` – co jest słyszane teraz (do 8 obiektów); `det list <n>` – wszystko, co wiadomo o
jednym.

### Dziennik wykryć

Każde wykrycie trafia też do dziennika w pamięci flash płytki, który przetrwa restarty i zaniki
zasilania: pierwszy alert o każdym dronie i możliwym dronie (cały, z pozycją, także gdy limit
alertów go wstrzymał), notatka o jego zniknięciu oraz to, co było jeszcze słyszane w chwili
wyłączenia wykrywania. Aktualizacji co minutę dziennik nie zapisuje. Czas to chwila zdarzenia:
pierwsza ramka drona, a dla notatki o zniknięciu – ostatnia.

```
> det log
node: det log: 4 entries, 1 of 512 kB (0%), times UTC
      12-16 18:05:37 Detector started, det autostart on
      12-16 18:04:24 DRONE TEST-HELTEC-0001 lost after 13s, closest 21.0 km
      12-16 18:04:10 DRONE TEST-HELTEC-0001 (RID WiFi) rssi -54
      drone 52.23105,21.01232 height 60 m, 8.0 m/s
      21.0 km SE (155°) of you | takeoff 21.2 km SE (155°)
      +1 older: 'det log <n>' (up to 50) or 'det log <day>'
```

| Komenda | Skutek |
|---|---|
| `det log` | 5 najnowszych wpisów i liczba starszych |
| `det log <n>`, `det log all` | n najnowszych wpisów, najwyżej 50; `all`: 50 |
| `det log <dzień>` | wpisy z jednego dnia: `2026-12-16`, `12-16`, `today`, `yesterday` (dni w strefie `time zone`; trzy ostatnie wymagają ustawionego zegara) |
| `det log clear` | usuwa cały dziennik |

- `(not followed further: det off)` – dron był jeszcze słyszany, gdy wykrywanie zostało wyłączone
  (albo praca przeszła na drugą płytkę, albo wyłączono możliwe drony).
- `POSSIBLE DRONE "…" is a drone with Remote ID` – możliwy dron, który się przedstawił; następny
  wpis to jego alert jako drona.
- Dziennik działa jak dziennik strażnika (rozdział 4): własne 512 kB, około 3000 alertów o dronach;
  alert przy zapełnieniu w 95%; potem, gdy brakuje miejsca, usuwana jest najstarsza ósma część.
  Czasy są w strefie `time zone`. Z jednostką detektora dziennik prowadzi Heltec.

### Sprawdzenie, że działa

`det selftest` przepuszcza zapisane ramki wzorcowe przez całą drogę, od dekodera do alertu, bez
użycia radia:

```
> det selftest
node: selftest OK
      ble ok, wifi beacon ok, wifi nan ok
      damaged frame rejected
      possible drone ok
      sample alert:
      ...
```

Radia nie sprawdza. Do tego służą liczniki `wifi` i `ble` w `det`: muszą rosnąć.

### Rzadziej używane

| Komenda | Skutek |
|---|---|
| `det wifi off`, `det ble off` (oraz `on`) | nasłuch tylko jednym z dwóch źródeł; przynajmniej jedno zostaje włączone |
| `det ch` | ramki WiFi odebrane na poszczególnych kanałach |

Ustawienia (autostart, odstęp aktualizacji, możliwe drony, wybór radia, lista ignorowanych) są
zapisywane i przetrwają restart. Samo `det on` nie jest zapisywane: do tego służy autostart.

## 4. Wykrywanie ataków na WiFi

### Włączanie

| Komenda | Skutek |
|---|---|
| `guard on`, `guard off` | rozpoczęcie i zakończenie |
| `guard autostart on` / `off` | samoczynny start po restarcie (domyślnie: wyłączony) |
| `guard` | stan |
| `guard list` | trwające ataki i narzędzia ataku w pobliżu |
| `guard stats`, `guard stats reset` | liczniki, także przy wyłączonym strażniku; wyzerowanie |
| `guard log` | dziennik ataków (niżej) |

`guard` i `det` są niezależne: radio słucha, dopóki włączony jest przynajmniej jeden z nich.

```
> guard
node: guard ON, autostart on, running 2h 10m
      counting since 2026-12-14 18:02 UTC, watching 1d 21h, attacks 3
      disconnect frames: 1791 (0 to all devices), repeats: 33
      networks heard: 43, most sharing a clock: 1
      attacks now: 0 | tools nearby: 0 | alerts: 9
      watched networks: 2
```

Kilka ramek rozłączających to rzecz normalna: wysyłają je także routery. Linia liczenia i liczniki
działają jak w `det` (`guard stats reset` je zeruje); `networks heard` i `most sharing a clock`
dotyczą bieżącej pracy. `(learning)` po `networks heard` oznacza pierwsze 30 s, w których
strażnik poznaje otoczenie.

### Co znaczą alerty

Każdy alert mówi, co się dzieje, której sieci dotyczy albo z jakiego adresu pochodzi, na którym
kanale i z jaką siłą sygnału. O trwającym ataku strażnik przypomina co 5 minut
(`WIFI ATTACK goes on: …`); 30 s po jego ustaniu przychodzi podsumowanie (`WIFI ATTACK over: …`).
Ramki rozłączające często przychodzą seriami z przerwami, na przykład od routera, który raz po raz
wyrzuca jedno urządzenie: serie w odstępach do 10 minut to jeden atak, a jego podsumowanie
przychodzi po 10 minutach ciszy, z liczbą serii (`lasted 1h 15m in 92 bursts`). Jeśli sieć była
słyszana, jak się ogłasza, alert podaje jej nazwę w cudzysłowie i kanał, na którym pracuje.

| Alert zaczyna się od | Co się dzieje | Co możesz zrobić |
|---|---|---|
| `WIFI ATTACK: deauth flood on "<sieć>" <adres> ch 6, 14 frames in 2 s, …` | Ktoś wysyła ramki wyrzucające urządzenia z sieci o tym adresie. Zwykle pierwszy krok przechwytywania hasła WiFi albo zwykłe zakłócanie | Jeśli to Twoja sieć: spodziewaj się zrywanych połączeń. Routery i urządzenia z „ochroną ramek zarządzających” (część WPA3, opcja w WPA2) ignorują takie ramki |
| `WIFI ATTACK: network flood, 28 new networks in 3 s, …` albo `… 12 networks from one transmitter, …` | Jedno urządzenie ogłasza dziesiątki nieistniejących sieci | Uciążliwość; nie łącz się z nieznanymi sieciami |
| `WIFI ATTACK: fake networks, like ESP32 Marauder (…), 8 networks, …` | Kilka fałszywych sieci ze śladem znanego narzędzia | jak wyżej |
| `WIFI ATTACK: karma, <adres> gives 5 network names, …` | Jeden nadajnik odpowiada na każdą nazwę sieci, o którą pytają telefony w pobliżu, żeby same się z nim połączyły | Wyłącz automatyczne łączenie z otwartymi sieciami, których kiedyś użyłeś; nie loguj się nigdzie przez sieć, która „pojawiła się sama” |
| `WIFI ATTACK: evil twin of "<Twoja sieć>": …` | Ktoś ogłasza sieć pod nazwą tej, którą pilnujesz (patrz niżej) | Nie wpisuj hasła WiFi nigdzie, gdzie ktoś o nie prosi; sprawdź, z którym nadajnikiem połączone są Twoje urządzenia |
| `WIFI TOOL: Pwnagotchi nearby, …`, `WIFI TOOL: network "pwned" …` | Pokazało się znane narzędzie ataku: Pwnagotchi albo sieć, którą narzędzie zakłada pod domyślną nazwą | Ktoś w pobliżu ma takie narzędzie; samo w sobie nie jest to atak |

Szczegóły, które mogą pojawić się w alercie:

- `to all devices`, `both ways`, `from the network`: do kogo adresowano rozłączenia.
- `reason 7`: kod przyczyny wpisany w ramkach.
- `like aireplay-ng`, `like ESP32 Marauder`: do czego ramki są podobne. Wskazówka, nie dowód:
  nazywa wzorzec, nie nadawcę.
- `e.g. "TEST-FLOOD-026"`: jedna z usłyszanych nazw.
- `open (yours: WPA2)`, `WPA2 like yours`: jak zabezpieczony jest bliźniak w porównaniu z Twoją
  siecią.

Moduł nie potrafi powiedzieć, gdzie jest nadajnik; jest tylko siła sygnału.

### Dziennik ataków

Wszystko, co strażnik wykrył, trafia też do dziennika w pamięci flash płytki, który przetrwa
restarty i zaniki zasilania: początek i koniec każdego ataku i każdego narzędzia ataku w pobliżu,
ataki jeszcze trwające w chwili, gdy strażnik przestał je śledzić, restarty pilnowanych sieci,
`guard on` / `guard off` i każdy start urządzenia. Tekst jest taki jak w alercie; czas to chwila
zdarzenia (koniec ataku: jego ostatnia ramka, choć podsumowanie przychodzi później).

```
> guard log
node: guard log: 37 entries, 5 of 512 kB (0%), times UTC
      12-16 16:18:11 WIFI ATTACK over: deauth flood on 02:47:55:41:52:44 ch 6, lasted 3s, 73 frames, …
      12-16 16:18:08 WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 40 frames in 1 s, …
      12-16 15:43:04 Guard ON
      12-16 15:43:01 Guard OFF
      12-16 15:37:52 Detector started, guard autostart on
      +32 older: 'guard log <n>' (up to 50) or 'guard log <day>'
```

| Komenda | Skutek |
|---|---|
| `guard log` | 5 najnowszych wpisów i liczba starszych |
| `guard log <n>` | n najnowszych wpisów, najwyżej 50 |
| `guard log <dzień>` | wpisy z jednego dnia: `2026-12-16`, `12-16`, `today`, `yesterday` (dni w strefie `time zone`; trzy ostatnie wymagają ustawionego zegara) |
| `guard log clear` | usuwa cały dziennik |

- `not followed further (guard off): …` – atak jeszcze trwał, gdy strażnik został wyłączony (albo
  praca przeszła na drugą płytkę): to, co było o nim wiadomo w tej chwili.
- `[clock not set, up 2h 13m]` zamiast daty: wpis pochodzi z czasu, gdy zegar nie był ustawiony,
  i nic z tamtej pracy nie wskazuje daty; pokazany jest czas od tamtego startu.
- Dziennik mieści do 512 kB, około 4000 wpisów. Przy zapełnieniu w 95% przychodzi alert; potem, gdy
  brakuje miejsca, usuwana jest najstarsza ósma część dziennika, a zapis trwa dalej.
- Z jednostką detektora dziennik nadal prowadzi Heltec: jednostka wysyła swoje wpisy przewodami
  i przechowuje je, dopóki nie dotrą.
- Wpisy są zapisywane 2 s po zdarzeniu, najczęściej raz na 30 s: zanik zasilania w tej chwili może
  kosztować najnowsze z nich (same alerty do Ciebie dotarły).

### Pilnowanie własnej sieci

Strażnik może pilnować do 4 sieci przed „złym bliźniakiem”: nadajnikiem, który używa tej samej
nazwy, żeby zwabić Twoje urządzenia. Dla każdej pamięta nazwę, adresy jej nadajników (do 8:
router, wzmacniacze, punkty mesh) i sposób zabezpieczenia.

1. Stań tam, gdzie płytka będzie pracować, i wykonaj skan:

   ```
   > guard scan
   node: Scanning for 10 s: the list follows
   node: 1. "HomeNet" ch 6, -34, WPA2
         2. "Cafe" ch 11, -50, WPA2, 2 transmitters
         3. "Guest" ch 2, -63, open
         guard watch <number> to watch one
   ```

2. Wybierz swoją po numerze:

   ```
   > guard watch 1
   node: Watching "HomeNet": WPA2, 1 transmitter
   ```

3. `guard watch` bez numeru pokazuje pilnowane sieci, `guard unwatch <n>` usuwa jedną z nich.

Od tej chwili alert przychodzi, gdy nazwę ogłasza nadajnik, którego wcześniej nie było, gdy znany
nadajnik nagle ogłasza słabsze zabezpieczenie albo gdy znany adres słychać na przemian z dwóch
urządzeń.

**Po zmianie w sieci** – nowy router, dołożony wzmacniacz albo punkt mesh, zmienione
zabezpieczenie – naucz strażnika sieci od nowa, inaczej jej nowe części będą zgłaszane:

```
> guard learn 1
node: Learning "HomeNet" anew: listening for 10 s
node: Learned "HomeNet": WPA2, 2 transmitters
```

Skan i naukę wykonuj w chwili bez alertów: przyjmują wszystko, co wtedy ogłasza daną nazwę. Skan
słucha przez 10 s na zmieniających się kanałach, więc słaby nadajnik może zostać pominięty; jeśli
liczba nadajników wygląda na za małą, powtórz `guard learn`. Bez jednostki detektora słyszane
jest tylko pasmo 2,4 GHz: strona 5 GHz routera nie jest ani poznawana, ani pilnowana (z
jednostką jest: rozdział 5). Sieci ukrytej nie da się pilnować.

Lista cudzych sieci pokazywana jest tylko na `guard scan` i nie jest zapisywana.

### Kiedy alert może być fałszywy

- Router, który sam rozłącza urządzenie, wysyła kilka takich ramek. Progi są ustawione powyżej
  tego, ale fałszywy alert jest możliwy.
- W ruchu przez miasto nowe sieci pojawiają się cały czas; wiele naraz może zostać uznane za
  zalew.
- Własna sieć po zmianie, o której strażnik nie wie (`guard learn`).
- Punkt dostępowy ogłaszający dziesięć lub więcej sieci z jednego radia albo cztery lub więcej
  nazw pod jednym adresem zostałby zgłoszony jako zalew albo karma.

## 5. Jednostka detektora (opcja)

Do Helteca można w urządzeniu dołączyć przewodami drugą małą płytkę (ESP32-C5). Przejmuje ona
wykrywanie i dodaje **pasmo 5 GHz**; Heltecowi zostaje MeshCore, LoRa, telefon i ekran. Niczego
nie trzeba ustawiać: Heltec znajduje jednostkę przy starcie, wpisuje jej program, gdy nie ma
żadnego albo ma starszy, i od tej chwili `det` i `guard` pracują na jednostce. Jak ją podłączyć:
[README](../README.md#detector-unit-optional) (po angielsku).

W komendach nic się dla Ciebie nie zmienia. Co zauważysz:

- **Słychać więcej.** Remote ID i sieci dronów w paśmie 5 GHz, ataki na sieci 5 GHz, a oba pasma
  przez większą część czasu: gdy jednostka słucha pasma 5 GHz i Bluetooth, własne radio Helteca
  słucha dla niej pasma 2,4 GHz.
- **`det` ma jedną linię więcej**, `wifi 5 GHz: 2686 frames`, a `guard scan` pokazuje sieci z obu
  pasm.
- **Komunikaty o jednostce** na `NodeCmd`:

  | Komunikat | Znaczenie |
  |---|---|
  | `Detector unit connected (0.7.0): detection runs on the unit` | jednostka przejęła pracę; `det` i `guard` działają dalej tak, jak były |
  | `Detector unit lost: detection continues on this board` | jednostka zamilkła; Heltec wykrywa sam (tylko 2,4 GHz) i restartuje jednostkę, która przejmie pracę z powrotem, gdy odpowie |
  | `Detector unit: writing its program into it (try 1 of 3). Detection runs on this board meanwhile.`, potem `Detector unit: program written in 22 s, starting it` | po aktualizacji firmware Helteca albo z nową jednostką: jednostka dostaje program pasujący do tego firmware |
  | `Detector unit does not answer: detection runs on this board. If the unit was removed: unit forget` | płytka, która miała jednostkę, nie znajduje jej po starcie: sprawdź przewody albo wyślij `unit forget`, jeśli jednostka została usunięta na stałe |
  | `Detector unit FAILED 3 times in a row: switched off until this board restarts, …` | jednostka wciąż zawodzi; Heltec pracuje sam. Zrestartuj płytkę, żeby spróbować ponownie |
  | `Detector unit reports: …` | autotest jednostki znalazł usterkę albo jednostka zrestartowała się z powodu, który nie powinien się zdarzyć (awaria programu, watchdog, spadek napięcia) |

- **`unit`** mówi, co się dzieje z jednostką:

  ```
  > unit
  node: unit: 0.7.0, connected 2h 10m
        self-test OK, last restart: power on, psram 8192 k
        this board's radio: listens for the unit (WiFi 2.4 GHz, guard)
  ```

  Ostatnia linia mówi, czy własne radio Helteca pomaga jednostce. `not asked for` znaczy, że
  wykrywanie jest wyłączone; `NOT used (…)` – że radio nie mogło ruszyć; jednostka słucha wtedy
  sama obu pasm.

- **Gdy `det` i `guard` są oba wyłączone, jednostka jest po pół minuty wyłączana**, żeby
  oszczędzać baterię; `unit` i `status` pokazują wtedy `asleep`. Następna komenda `det` albo
  `guard` sama ją budzi, a odpowiedź przychodzi ok. 3 s później niż zwykle.

**Pilnowane sieci po dołożeniu jednostki.** Sieć wzięta pod pilnowanie, zanim była jednostka,
jest znana tylko z nadajników 2,4 GHz. Jej nadajniki 5 GHz byłyby teraz zgłaszane jako evil
twin: wyślij raz `guard learn <n>` dla każdej pilnowanej sieci.

Ograniczenia: Remote ID przez Bluetooth 5 Long Range nadal nie jest odbierane. W paśmie 5 GHz
kanał 149 (tam nadawane jest Remote ID) jest słuchany przez jedną trzecią czasu; każdy inny kanał
5 GHz tylko przez dziesiątą część sekundy mniej więcej co 4 s, więc dron na takim kanale jest
zgłaszany po kilku sekundach, czasem po pół minuty.

## 6. Oszczędzanie baterii

Zmierzone na gnieździe USB płytki (5 V), firmware Bluetooth, z modułem GNSS:

| Stan | Prąd |
|---|---|
| sam companion | 109 mA |
| `det on`, `guard on` | 149 mA |
| sam companion, GNSS wyłączony | 85 mA |
| `det on`, `guard on`, GNSS wyłączony | 123 mA |
| `det on`, `guard on`, GNSS wyłączony, LoRa wyłączone | 108 mA |

Co można wyłączyć:

- **GNSS** (24 mA): w aplikacji MeshCore, w ustawieniach płytki. Ustaw wtedy pozycję ręcznie,
  żeby alerty o dronach nadal podawały odległości.
- **LoRa** (15 mA), gdy potrzebny jest wykrywacz, a nie komunikator:

  | Komenda | Skutek |
  |---|---|
  | `lora off` | radio LoRa śpi: żadnego ruchu w sieci mesh. Połączenie z telefonem, `NodeCmd`, `det` i `guard` działają jak dotąd |
  | `lora on` | z powrotem włączone, bez restartu |
  | `lora` | stan oraz ile w tym czasie nie zostało wysłane |
  | `lora autostart off` / `on` | czy LoRa jest włączone po restarcie (domyślnie: tak) |

  Przy wyłączonym LoRa nic nie jest odbierane: wiadomości wysłane do Ciebie w tym czasie dla tej
  płytki przepadają. Wiadomość wysyłana z aplikacji jest odrzucana od razu; aplikacja pokazuje
  błąd, a na `NodeCmd` przychodzi `LoRa is OFF: message NOT sent. 'lora on' switches LoRa on`.

- **Samo wykrywanie** (39 mA): `det off` i `guard off`, gdy nie jest potrzebne.

Z jednostką detektora (rozdział 5), przy wyłączonym GNSS, obie płytki razem: 205 mA z
włączonymi `det` i `guard`, ok. 70 mA z oboma wyłączonymi (jednostka jest wtedy wyłączona).

Radio Bluetooth samo śpi między swoimi zdarzeniami; niczego nie trzeba w tym celu włączać.
Gdyby połączenie z telefonem kiedyś sprawiało kłopoty, `bt sleep off` trzyma radio obudzone
(ok. 55 mA więcej zawsze, gdy płytka sama nie nasłuchuje), a `bt sleep on` przywraca usypianie,
po restarcie, jeśli tak mówi odpowiedź. `bt` pokazuje stan.

Nadawanie LoRa z mocą 22 dBm pobiera ok. 570 mA przez pół sekundy. Czas pracy na baterii nie
został jeszcze zmierzony.

## 7. Raport status

```
> status
node: module 0.7.0 | MeshCore v1.19.0 (3 Dec 2026)
      LoRa ON, BT sleep ON, det ON, guard ON
      unit: 0.7.0, connected 9h 14m
      up 0d 09:15, bat 4.12 V
      last restart: power on
      previous run: at least 2d 03h, heap min 47 k, stack min 4332, alerts 0
      noise -92 dBm, last rx -98 dBm / snr 6.5
      rx 1520 (err 14), tx 31, tx air 16 s
      contacts 181, unread queue 0
      saves: contacts 3 (copy b, 3.9 s), channels 0 (copy a)
      heap free 53 k, min 47 k | stack min 4552
      psram free 1887 k of 2045 k
```

| Linia | Znaczenie |
|---|---|
| `module … \| MeshCore …` | wersja tego modułu i firmware MeshCore, w które jest wbudowany |
| `LoRa ON, BT sleep ON, det ON, guard ON` | co jest teraz włączone |
| `unit: …` | tylko na płytce z jednostką detektora: wersja jej programu i stan – `connected` (połączona), `asleep` (uśpiona, bo wykrywanie jest wyłączone), `lost` (utracona) albo trwające wpisywanie programu |
| `up …, bat …` | czas od startu; napięcie baterii |
| `last restart` | dlaczego płytka ostatnio wystartowała: `power on` (także przycisk reset i wgranie firmware), `supply voltage dropped (brownout)` – spadek napięcia zasilania, `firmware crash` – awaria programu, `watchdog (firmware hung)` – zawieszenie programu, … |
| `previous run` | jak przebiegła praca przed tym restartem: jej długość, najmniejsza wolna pamięć i stos, liczba alertów. Notowane co kwadrans, stąd „at least” (co najmniej) |
| `noise`, `last rx` | LoRa: poziom szumu, sygnał ostatniego pakietu. Przy wyłączonym LoRa ta linia mówi o tym |
| `rx`, `tx`, `tx air` | pakiety LoRa odebrane (z błędami), wysłane oraz czas nadawania |
| `contacts`, `unread queue` | kontakty MeshCore; wiadomości czekające na telefon |
| `saves` | ile razy od startu zapisano kontakty i kanały, która z dwóch kopii jest bieżąca, ile trwał ostatni zapis |
| `heap`, `stack`, `psram` | wolna pamięć. Pamięć wewnętrzna (`heap`) jest tą, której bywa mało: powinna zostawać powyżej 40 k |

## 8. Po restarcie

Płytka mówi na `NodeCmd`, z czym wystartowała:

```
node: Detect started after reboot: wifi scanning, ble scanning
node: Guard started after reboot
node: LoRa started after reboot
```

- `det` i `guard` ruszają same tylko z włączonym autostartem.
- Na płytce z jednostką detektora jednostka przejmuje pracę kilka sekund później:
  `Detector unit connected (0.7.0): detection runs on the unit`, a po nim `Detect started: …`
  i `Guard started` od jednostki. Po aktualizacji firmware jednostka najpierw dostaje swój
  program, co trwa pół minuty.
- Przy `lora autostart off` komunikat brzmi
  `LoRa is OFF (lora autostart off): no mesh traffic. 'lora on' switches it on`.
- Po restarcie, który nie powinien się zdarzyć (spadek napięcia, awaria, watchdog), jeden alert
  podaje przyczynę: `Module restarted: supply voltage dropped (brownout)`.
- `Stored contacts: a restart cut the last save short. The copy from before that save is in use.`
  – restart nastąpił, gdy MeshCore zapisywał listę kontaktów. Nic nie jest uszkodzone: używana jest
  lista sprzed tego zapisu.

Co przetrwa restart i zanik zasilania: wszystkie ustawienia `det`, `guard` i `lora`, lista
ignorowanych, pilnowane sieci, dziennik wykryć, dziennik strażnika, liczniki `det` i `guard` (bez
ostatnich najwyżej 5 minut) i podsumowanie poprzedniej pracy. Liczniki `status` zaczynają od zera.

## 9. Gdy coś jest nie tak

| Co widzisz | Co zrobić |
|---|---|
| Brak kanału `NodeCmd` w aplikacji | Powstaje przy pierwszym uruchomieniu tego firmware: połącz aplikację ponownie, żeby jeszcze raz odczytała kanały |
| `Unknown command '…'. Send 'help'.` | Literówka albo wiadomość trafiła na `NodeCmd` przez pomyłkę |
| `Busy: a command was dropped, send it again.` | Kilka komend przyszło szybciej, niż dało się je wykonać: wyślij ponownie |
| Odpowiedź przychodzi z opóźnieniem | MeshCore zatrzymuje się na kilka sekund przy każdym zapisie listy kontaktów; komenda zostanie wykonana zaraz potem |
| `Detect NOT started: …`, `wifi: unavailable (…)`, `ble: unavailable (…)` | Radio nie wystartowało; tekst w nawiasie mówi dlaczego. `det off`, `det on`; jeśli to nie pomaga, zrestartuj płytkę |
| Brak alertu o dronie, którego widzisz | Czy `det` jest włączone (`status`)? Czy liczniki w `det` rosną? Czy dron w ogóle nadaje Remote ID w 2,4 GHz (rozdział 1)? Resztę sprawdza `det selftest` |
| Alert bez odległości i kierunku | Płytka nie wie, gdzie jest: ustaw pozycję w aplikacji albo poczekaj na GPS |
| Najpierw `DRONE noID-…`, potem ten sam dron z identyfikatorem | Pierwszy komunikat Bluetooth nie zawierał jeszcze identyfikatora; oba stają się jednym obiektem |
| Kilka alertów naraz po połączeniu telefonu | Czekały w kolejce, gdy telefon był rozłączony |
| `WIFI: watched network "…" restarted (…)` | To nie alert: router pilnowanej sieci uruchomił się ponownie (restart, nocna aktualizacja od dostawcy). Nic nie trzeba robić |
| Alerty `evil twin` o własnej sieci | Sieć się zmieniła (wzmacniacz, nowy router, ustawienie zabezpieczeń) albo dołożono jednostkę detektora, która słyszy teraz jej nadajniki 5 GHz: `guard learn <n>` |
| `Detector unit does not answer: …` | Jednostka nie została znaleziona po starcie: sprawdź jej przewody i zasilanie. Jeśli została usunięta na stałe: `unit forget` |
| `Detector unit lost: …`, raz po raz | Jednostka restartuje się albo zawiesza: `unit` pokazuje, dlaczego ostatnio wystartowała. Słabe zasilanie widać jako `brownout` |
| `Detector unit is waking up: send the command again.` | Przyszły trzy komendy, gdy jednostka – wyłączona, bo wykrywanie było wyłączone – dopiero startowała: wyślij ostatnią jeszcze raz |
| `Scan FAILED: the second radio did not answer; try again` | Część listy usłyszana przez własne radio Helteca nie dotarła na czas: powtórz `guard scan` |
| `LoRa is OFF: message NOT sent` | `lora on` |
| `storage: a damaged file was ignored`, `(NOT saved: storage error)` | Zapisanego pliku modułu nie dało się odczytać albo zapisać; używane są ustawienia domyślne. Ustaw ustawienie ponownie; jeśli to się powtarza, wgraj firmware jeszcze raz |
| `heap min` w `status` poniżej 40 k | Kończy się pamięć wewnętrzna: zgłoś to w zgłoszeniach (issues) projektu, z całym `status` |
| `last restart: supply voltage dropped (brownout)` | Zasilanie nie wytrzymało: inna ładowarka, kabel albo bateria |

## 10. Wszystkie komendy

Wpisywane na kanale `NodeCmd`.

| Komenda | Co robi |
|---|---|
| `help` | lista komend |
| `ping` | odpowiada `pong` |
| `status` | raport z rozdziału 7 |
| `testalert [sekundy]` | próbny alert po tym czasie (domyślnie 10 s) |
| `time zone`, `time zone eu +1`, `time zone +h`, `time zone utc` | strefa pokazywanych czasów; czas letni UE; stałe przesunięcie; UTC (domyślnie) |
| **Wykrywanie dronów** | |
| `det` | stan i liczniki |
| `det on`, `det off` | start, stop |
| `det autostart on\|off` | start po restarcie |
| `det list` | drony słyszane teraz |
| `det list <n>` | wszystko o dronie `n` z listy |
| `det log`, `det log <n>`, `det log <dzień>`, `det log clear` | dziennik wykryć: 5 najnowszych; n najnowszych (do 50, `all`: 50); jeden dzień; wyczyszczenie |
| `det stats`, `det stats reset` | liczniki od ostatniego wyzerowania; wyzerowanie |
| `det update <sekundy>\|off` | odstęp aktualizacji o dronie (10–3600 s, domyślnie 60) |
| `det possible on\|off` | alerty o sieciach WiFi wyglądających na drona |
| `det ignore <n>`, `det ignore`, `det ignore clear` | nie zgłaszaj więcej możliwego drona `n`; lista ignorowanych; wyczyszczenie tej listy |
| `det selftest` | sprawdzenie dekodera i alertu |
| `det wifi on\|off`, `det ble on\|off` | nasłuch tylko jednym źródłem radiowym |
| `det ch` | ramki WiFi na poszczególnych kanałach |
| **Wykrywanie ataków na WiFi** | |
| `guard` | stan i liczniki |
| `guard on`, `guard off` | start, stop |
| `guard autostart on\|off` | start po restarcie |
| `guard list` | trwające ataki, narzędzia ataku w pobliżu |
| `guard stats`, `guard stats reset` | liczniki od ostatniego wyzerowania; wyzerowanie |
| `guard log`, `guard log <n>`, `guard log <dzień>`, `guard log clear` | dziennik ataków: 5 najnowszych; n najnowszych (do 50); jeden dzień; wyczyszczenie |
| `guard scan` | sieci WiFi słyszane teraz (lista przychodzi po 10 s) |
| `guard watch <n>` | pilnuj sieci `n` z ostatniego skanu |
| `guard watch` | pilnowane sieci |
| `guard unwatch <n>` | przestań pilnować sieci `n` |
| `guard learn <n>` | naucz się pilnowanej sieci `n` od nowa |
| **LoRa** | |
| `lora` | stan |
| `lora on`, `lora off` | radio LoRa włączone, wyłączone (wyłączone oszczędza baterię; brak ruchu w sieci mesh) |
| `lora autostart on\|off` | LoRa włączone po restarcie (domyślnie tak) |
| **Bluetooth** | |
| `bt` | czy radio Bluetooth śpi między swoimi zdarzeniami |
| `bt sleep on\|off` | usypianie włączone, wyłączone (domyślnie włączone; wyłączone trzyma radio obudzone i zużywa więcej baterii) |
| **Jednostka detektora** (tylko na płytce, która ją ma) | |
| `unit` | co się dzieje z jednostką, co znalazł jej autotest, czy radio tej płytki słucha dla niej |
| `unit forget` | jednostka została usunięta na stałe: nie zgłaszaj jej braku przy następnym starcie |
