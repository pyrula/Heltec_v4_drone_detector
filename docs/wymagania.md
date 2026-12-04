# Wymagania

Co moduł ma robić i w jakim stanie jest każde wymaganie. Instrukcja budowania i wgrywania:
[integracja_meshcore.md](integracja_meshcore.md).

| Status | Znaczenie |
|---|---|
| Gotowe | zbudowane i sprawdzone na sprzęcie |
| W budowie | część działa, reszta w trakcie |
| Planowane | uzgodnione, jeszcze nie zaczęte |
| Odłożone | nie w tej wersji |

Priorytety: **M** – musi być, **S** – powinno być, **C** – mile widziane.

## Zasada: moduł nie powiela aplikacji

Wymaganie wchodzi do projektu tylko wtedy, gdy spełnia co najmniej jeden warunek:

1. **Działa bez telefonu** – zbiera dane albo reaguje, gdy aplikacja jest rozłączona.
2. **Działa samo** – powiadamia o zdarzeniu, o które nikt nie pytał.
3. **Używa sprzętu, którego aplikacja nie widzi** – radio WiFi i Bluetooth modułu, dodatkowe
   czujniki, układy zasilania.

## Stan projektu

| Część | Zakres | Stan |
|---|---|---|
| Kanał komend | kanał `NodeCmd` w aplikacji MeshCore: komendy, odpowiedzi, alerty | Gotowe |
| Wykrywanie dronów | Remote ID przez WiFi i Bluetooth, sieci WiFi typowe dla dronów | Gotowe; pomiar zasięgu w terenie czeka na zasilanie bateryjne |
| Wykrywanie ataków na WiFi | zalew rozłączeń, zalew fałszywych sieci, podszywanie się pod sieć | W budowie: zalew rozłączeń i zalew fałszywych sieci gotowe |
| Zasilanie bateryjne | praca w terenie przez dobę, ochrona akumulatora | Planowane |

Sprzęt: Heltec WiFi LoRa 32 V4 (ESP32-S3, pamięć zewnętrzna PSRAM). Baza: MeshCore `companion-v1.19.0`.

## 1. Kanał komend

Zwykły kanał w aplikacji MeshCore, na którym pisze się komendy do własnego modułu. Aplikacja nie
wymaga żadnych zmian.

| ID | Wymaganie | Status |
|---|---|---|
| K-01 | Kanał `NodeCmd` tworzy się sam przy pierwszym starcie, z losowym kluczem | Gotowe |
| K-02 | Tekst wysłany na kanale jest wykonywany jako komenda i nie jest nadawany przez LoRa | Gotowe |
| K-03 | Odpowiedzi i alerty przychodzą jako wiadomości na tym samym kanale, od nadawcy `node` | Gotowe |
| K-04 | Alerty czekają w kolejce na telefon i pokazują się na ekranie OLED, gdy telefon jest rozłączony | Gotowe |
| K-05 | Komendy działają niezależnie od wielkości liter, także z prefiksem `/` lub `!` | Gotowe |
| K-06 | Komendy przyjmowane są tylko z połączonej aplikacji właściciela, nigdy z radia | Gotowe |
| K-07 | Komendy: `help`, `ping`, `status`, `testalert [s]` | Gotowe |
| K-08 | Nowe funkcje dochodzą jako osobne moduły, bez przerabiania plików MeshCore | Gotowe |

## 2. Wykrywanie dronów

### Cel

Moduł sam, bez udziału telefonu, wykrywa drony w pobliżu i powiadamia o nich na kanale `NodeCmd`.
Używa radia WiFi i Bluetooth wbudowanego w płytkę, do którego aplikacja MeshCore nie ma dostępu.

### Jak to działa

1. Po komendzie `det on` moduł **tylko słucha** pasma 2,4 GHz: ramek WiFi na kanałach 1–13
   i rozgłoszeń Bluetooth. Niczego nie nadaje.
2. W odebranych ramkach szuka **Remote ID**, czyli „numeru rejestracyjnego”, który dron nadaje
   otwartym tekstem: identyfikator, pozycję, wysokość, prędkość oraz pozycję pilota.
3. Dodatkowo rozpoznaje **sieci WiFi typowe dla dronów** (po nazwie sieci i producencie), co łapie
   część starszych i zabawkowych modeli bez Remote ID.
4. Gdy pojawi się nowy dron, moduł wysyła **alert**. Jeśli zna własną pozycję, podaje odległość
   i kierunek do drona i do pilota. Potem przysyła rzadkie aktualizacje i informację, że dron zniknął.
5. Wszystko działa także przy rozłączonym telefonie: alerty czekają w kolejce i pokazują się na
   ekranie, a historia wykryć jest dostępna komendą.

### Co wykryje, a czego nie

| Rodzaj drona | Wykrycie | Dlaczego |
|---|---|---|
| Z Remote ID nadawanym przez WiFi 2,4 GHz lub Bluetooth 4 | Tak, z pozycją drona i pilota | Jawny, ustandaryzowany sygnał |
| Z Remote ID tylko w paśmie 5 GHz | Nie | Płytka ma radio wyłącznie 2,4 GHz |
| Z Remote ID tylko przez Bluetooth 5 Long Range | Niepewne | Nie sprawdzono; możliwy konflikt z połączeniem aplikacji |
| Bez Remote ID, sterowany przez WiFi (starsze DJI, Parrot, zabawki) | Tak, jako „możliwy dron”, bez pozycji | Rozpoznanie po nazwie sieci i producencie |
| Bez Remote ID, z własnym łączem radiowym (DJI OcuSync, FPV, ELRS) | Nie | Tego sygnału układ WiFi/Bluetooth nie potrafi odebrać |

W UE Remote ID jest obowiązkowy od 1.01.2024 dla dronów klas C1 i wyższych oraz w kategorii
szczególnej. Odbiór był sprawdzany wyłącznie z nadajnikiem testowym i na wzorcowych ramkach
projektu OpenDroneID, nie z prawdziwym dronem.

### Skanowanie

| ID | Wymaganie | Prio | Status | Uwagi |
|---|---|---|---|---|
| W-01 | Nasłuch WiFi na kanałach 1–13 pasma 2,4 GHz, z przeskakiwaniem między kanałami | M | Gotowe | |
| W-02 | Kanał 6 jest odwiedzany częściej niż pozostałe, bo tam nadawana jest większość Remote ID | S | Gotowe | Kanał 6 co trzeci krok, losowy czas postoju 90–149 ms |
| W-03 | Nasłuch rozgłoszeń Bluetooth 4 równolegle z połączeniem aplikacji | M | Gotowe | |
| W-04 | Moduł wyłącznie odbiera: nie wysyła żadnych ramek WiFi ani zapytań Bluetooth | M | Gotowe | |
| W-05 | Skanowanie nie zrywa połączenia z aplikacją: 30 minut pracy bez rozłączenia, komendy odpowiadają w ciągu 5 s | M | Gotowe | Próba 30-minutowa bez rozłączenia |
| W-06 | Skanowanie nie pogarsza pracy w sieci MeshCore: wiadomości LoRa przychodzą i wychodzą jak dotąd | M | Gotowe | Sprawdzone przy skanie włączonym i wyłączonym |
| W-07 | Gdy moduł łączy się z aplikacją przez WiFi zamiast Bluetooth, skan WiFi jest niedostępny, a komenda mówi dlaczego; skan Bluetooth działa dalej | M | W budowie | |
| W-08 | Eksperyment: odbiór Bluetooth 5 Long Range bez zrywania połączenia z aplikacją | C | Planowane | |

### Sterowanie

| ID | Wymaganie | Prio | Status | Uwagi |
|---|---|---|---|---|
| S-01 | `det on` i `det off` włączają i wyłączają wykrywanie; odpowiedź potwierdza nowy stan | M | Gotowe | |
| S-02 | Po restarcie modułu wykrywanie jest domyślnie wyłączone, bo jest zasobożerne | M | Gotowe | |
| S-03 | `det autostart on/off` decyduje, czy wykrywanie startuje samo po restarcie; ustawienie jest zapisane trwale, domyślnie `off` | M | Gotowe | |
| S-04 | `det` bez argumentów pokazuje stan: włączone czy nie, autostart, czas pracy, liczbę przejrzanych ramek WiFi i rozgłoszeń Bluetooth, liczbę obiektów widocznych teraz i liczbę alertów | M | Gotowe | |
| S-05 | Tryb oszczędny (skan z przerwami) | S | Odłożone | Wróci razem z zasilaniem bateryjnym |
| S-06 | `det wifi on/off` i `det ble on/off` pozwalają wyłączyć jedno ze źródeł radiowych | C | Gotowe | |
| S-07 | `help` pokazuje komendy modułu | M | Gotowe | |
| S-08 | Pozostałe ustawienia (odstęp aktualizacji, alerty „możliwy dron”, wybór radia) są zapisane trwale; samo `det on` trwałe nie jest | M | Gotowe | |
| S-10 | `det ch` pokazuje liczbę odebranych ramek WiFi na każdym kanale | C | Gotowe | Diagnostyka przeskakiwania |
| S-12 | `status` pokazuje przyczynę ostatniego restartu; po restarcie z powodu spadku napięcia, awarii firmware albo watchdoga moduł wysyła o tym jednorazowy alert | S | Gotowe | Alert sprawdzony tylko przeglądem kodu |

### Drony z Remote ID

| ID | Wymaganie | Prio | Status | Uwagi |
|---|---|---|---|---|
| R-01 | Odczyt Remote ID nadawanego jako WiFi Beacon (ASTM F3411 / EN 4709-002) | M | Gotowe | |
| R-02 | Odczyt Remote ID nadawanego jako WiFi NAN na kanale 6 | M | Gotowe | |
| R-03 | Odczyt Remote ID nadawanego przez Bluetooth 4 | M | Gotowe | |
| R-04 | Z komunikatów odczytywane są: identyfikator drona, typ statku, pozycja, wysokość, prędkość i kurs, pozycja pilota lub miejsca startu, identyfikator operatora | M | Gotowe | |
| R-05 | Ramki uszkodzone lub niezgodne ze standardem są odrzucane i liczone; nigdy nie wywołują alertu | M | Gotowe | |
| R-06 | Dron słyszany kilkoma drogami naraz (WiFi i Bluetooth) jest jednym obiektem | S | Gotowe | Łączenie po identyfikatorze. Znane ograniczenie: zanim Bluetooth dostarczy identyfikator, może wyjść dodatkowy alert `noID-…`; potem obiekty się scalają |
| R-07 | Odczyt francuskiego wariantu Remote ID | C | Planowane | |
| R-08 | Odczyt starszego, firmowego DJI DroneID nadawanego w ramkach WiFi | C | Planowane | |

### Drony bez Remote ID – rozpoznanie po sieci WiFi

Moduł porównuje nazwę i adres każdej słyszanej sieci WiFi z tablicą wzorców: **początek nazwy
sieci** (np. `TELLO-`) oraz **producent nadajnika**, czyli pierwsze trzy bajty adresu przydzielone
firmie w rejestrze IEEE. Pasująca sieć staje się obiektem „możliwy dron”. Reaguje to także na inne
urządzenia tych producentów i na każdą sieć nazwaną jak dron – stąd słowo „możliwy”.

| ID | Wymaganie | Prio | Status | Uwagi |
|---|---|---|---|---|
| F-01 | Sieć WiFi pasująca do znanego wzorca drona (nazwa sieci lub producent) jest zgłaszana jako „możliwy dron” | S | Gotowe | DJI, Ryze/Tello, Parrot, Skydio, 3DR, zabawki z kamerą; bez Autel i Yuneec (brak wiarygodnych wzorców) |
| F-02 | Takie wykrycie jest wyraźnie odróżnione od pewnego (Remote ID) w alercie i na listach | S | Gotowe | |
| F-03 | Wzorce są w jednym pliku źródłowym, łatwym do uzupełniania | S | Gotowe | `firmware/src/detector/DronePatterns.cpp` |
| F-04 | `det possible on/off` włącza i wyłącza alerty tego rodzaju, bez wpływu na Remote ID | S | Gotowe | |
| F-05 | Do zgłoszenia wystarcza jedno z dwóch: pasująca nazwa sieci albo producent dronów; alert mówi, co pasowało | S | Gotowe | |
| F-06 | Sieć z ukrytą nazwą od producenta dronów jest zgłaszana z adresem zamiast nazwy | S | Gotowe | |
| F-07 | „Możliwy dron” jest śledzony jak dron: alert o pojawieniu się, aktualizacje i informacja o zniknięciu. Aktualizacja podaje siłę sygnału teraz i poprzednio oraz czas obserwacji | S | Gotowe | Pozycji nie ma, więc zmiana siły sygnału to jedyna wskazówka, czy się zbliża |
| F-08 | „Możliwy dron” jest na `det list` i w `det log` z wyraźnym oznaczeniem; `det list <nr>` pokazuje nazwę, adres, producenta, kanał i siłę sygnału | S | Gotowe | |
| F-09 | Przy pełnej tablicy 8 obiektów „możliwy dron” nigdy nie wypiera drona z Remote ID | S | Gotowe | Sprawdzone tylko w testach na PC |
| F-10 | Sieć o tym samym adresie co dron z Remote ID nie tworzy drugiego obiektu | S | Gotowe | Przy różnych adresach będą dwa obiekty |
| F-11 | Ta sama sieć po zniknięciu nie jest zgłaszana ponownie przez 1 minutę; w tym czasie jest śledzona i widoczna na `det list` | S | Gotowe | Krótka przerwa: ważniejszy jest wykryty dron niż spokój na granicy zasięgu |
| F-12 | `det ignore <nr>` dopisuje widoczną sieć do listy pomijanych (do 8, zapis trwały); `det ignore` pokazuje listę, `det ignore clear` ją czyści | C | Gotowe | Na stałe źródło fałszywych alertów, np. kamerę producenta dronów w sąsiedztwie |
| F-13 | Nazwy i adresy sieci, które nie pasują do wzorca, nie są zapisywane ani wysyłane | M | Gotowe | |
| F-14 | Odczyt nazwy sieci jest odporny na uszkodzone ramki i ma testy na PC | M | Gotowe | |

Wzorce nazw sieci (wielkość liter nie ma znaczenia):

| Początek nazwy sieci | Opis w alercie |
|---|---|
| `TELLO-` | DJI Tello |
| `RMTT-` | DJI RoboMaster TT |
| `Spark-` | DJI Spark |
| `Mavic-`, `Mavic_`, `DJI-MAVIC3`, `DJI-MINI3-Pro-` | DJI Mavic / Mini |
| `Phantom3_` | DJI Phantom 3 |
| `BebopDrone`, `Bebop2` | Parrot Bebop |
| `Anafi-` | Parrot Anafi |
| `ardrone_`, `ardrone2_` | Parrot AR.Drone |
| `SkyController` | Parrot (pilot) |
| `SoloLink_` | 3DR Solo |
| `FPV_WIFI_`, `YD-UFO-`, `YD_UFO_`, `XBM-720P-`, `Propel Sky Rider`, `Propel HD Video Drone`, `Sky Rider Vox-`, `360 Flight-`, `360-L Flight-` | zabawka z kamerą (`toy drone`) |

Producenci rozpoznawani po adresie (rejestr IEEE z 2026-12-02): SZ DJI Technology (10 prefiksów,
bez spółek od kamer i gimbali), Parrot SA (5), Skydio (1). Źródła wzorców: instrukcje producentów,
konfiguracja programu Kismet, rejestr IEEE.

### Alerty i listy

| ID | Wymaganie | Prio | Status | Uwagi |
|---|---|---|---|---|
| A-01 | Nowy dron wywołuje natychmiastowy alert na kanale `NodeCmd`; przy rozłączonym telefonie alert jest też na ekranie OLED | M | Gotowe | |
| A-02 | Alert zawiera: rodzaj wykrycia, identyfikator, siłę sygnału, pozycję i wysokość drona oraz pozycję pilota, o ile dron je nadaje | M | Gotowe | Pilot albo miejsce startu, zależnie od tego, co nadaje dron |
| A-03 | Gdy moduł zna własną pozycję, alert podaje odległość i kierunek do drona i do pilota; kierunek jako strona świata i azymut w stopniach | M | Gotowe | Na module, przy odległości ponad 20 km: zgodność z niezależnym wyliczeniem do 0,1 km; próby z bliska nie było |
| A-04 | Własna pozycja pochodzi z GPS, a gdy go nie ma – z pozycji ustawionej w aplikacji | M | Gotowe | Sprawdzone z pozycją ustawioną w aplikacji; droga przez GPS niesprawdzona osobno |
| A-05 | Dopóki dron jest widoczny, aktualizacja przychodzi najwyżej raz na 60 s; `det update <sekundy>` zmienia odstęp, `det update off` wyłącza aktualizacje | M | Gotowe | Zakres 10–3600 s; ustawienie zapisane trwale |
| A-06 | Po 90 s bez sygnału przychodzi informacja o zniknięciu, z czasem obserwacji i najmniejszą odległością | S | Gotowe | |
| A-07 | `det list` pokazuje obiekty widoczne teraz; `det list <nr>` wszystkie dane jednego obiektu | M | Gotowe | |
| A-08 | `det log` pokazuje ostatnie wykrycia z wiekiem, także z czasu, gdy telefon był rozłączony | M | Gotowe | `det log` – 5 ostatnich, `det log all` – wszystkie 20, `det log clear` – czyści |
| A-09 | Moduł śledzi do 8 obiektów naraz; gdy jest ich więcej, wypada najsłabiej słyszany, a pominięcia są liczone | M | Gotowe | Sprawdzone tylko w testach na PC |
| A-10 | Łącznie najwyżej 6 alertów na minutę, żeby nie zapchać kolejki wiadomości dla telefonu | M | Gotowe | Limit wspólny z wykrywaniem ataków |
| A-11 | Alerty mogą być dodatkowo przekazywane przez LoRa na wybrany prywatny kanał, żeby czujka zostawiona w terenie powiadamiała inne węzły | S | Odłożone | |
| A-12 | Dziennik wykryć przeżywa restart i zanik zasilania: jest zapisywany w pamięci flash przy każdej zmianie, najwyżej raz na 30 s. Po restarcie wpisy pokazują wiek, jeśli zegar był i jest ustawiony, a inaczej `before restart:` | S | Gotowe | Zapis w dwóch plikach na przemian, z sumą kontrolną: zanik zasilania w trakcie zapisu zostawia stan sprzed zapisu |

Przykłady:

```
node: DRONE 1581F5FJD239N00A (RID WiFi+BLE) rssi -71
drone 52.22970,21.01220 height 84 m, 6.0 m/s
310 m NE (42°) of you | pilot 450 m N (355°)
```

```
node: DRONE 1581F5FJD239N00A: 180 m E (93°), height 60 m, rssi -64
```

```
node: DRONE 1581F5FJD239N00A lost after 4m 10s, closest 120 m
```

```
node: POSSIBLE DRONE: WiFi "TELLO-5A3F21" (DJI Tello) rssi -58
node: POSSIBLE DRONE: hidden WiFi 60:60:1F:12:34:56 (maker DJI) rssi -70
node: POSSIBLE DRONE "TELLO-5A3F21": rssi -52 (was -58), 2m 05s
```

Kierunek jest podany dwojako: strona świata i azymut w stopniach (0° = północ, zgodnie z ruchem
wskazówek zegara). Na ekranie OLED zamiast znaku ° jest `deg`. Bez znanej pozycji modułu alert
podaje same współrzędne drona i pilota.

### Wymagania ogólne

| ID | Wymaganie | Prio | Status | Uwagi |
|---|---|---|---|---|
| N-01 | Prywatność: moduł nie zapisuje i nie wysyła danych urządzeń, które nie są wykryciem; z reszty ruchu zostają tylko liczniki | M | Gotowe | |
| N-02 | Dron nadający Remote ID w zasięgu jest zgłaszany w ciągu 15 s | M | Gotowe | Z bliska: najwolniej 7,8 s w 25 próbach; zasięg niezmierzony |
| N-03 | Z włączonym skanem wolna pamięć wewnętrzna nie spada poniżej 40 kB (do odczytania komendą `status`) | M | Gotowe | W wersji Bluetooth najmniej 51 kB |
| N-04 | Przy wyłączonym wykrywaniu radio WiFi jest wyłączone i moduł zachowuje się jak zwykły firmware | M | Gotowe | |
| N-06 | Dekoder Remote ID nie zależy od sprzętu i ma testy na PC na wzorcowych ramkach | M | Gotowe | |
| N-07 | `det selftest` przepuszcza wzorcowe ramki przez cały tor, od dekodera do alertu, bez użycia radia | S | Gotowe | |
| N-08 | Moduł jest w osobnych plikach, a zmiany w plikach MeshCore to krótkie zaczepy pod `#ifdef` | M | Gotowe | 23 linie w dwóch plikach |
| N-09 | Odbiór jest sprawdzony radiowo z nadajnikiem testowym | M | Gotowe | WiFi Beacon, NAN, Bluetooth 4 i sieć drona; bez prawdziwego drona |

### Znane ograniczenia

- Tylko pasmo 2,4 GHz. Dron nadający Remote ID wyłącznie w 5 GHz albo przez własne łącze radiowe
  jest niewidoczny.
- Zasięg nie został zmierzony w terenie; antena 2,4 GHz płytki jest mała.
- Dane Remote ID deklaruje sam dron i można je sfałszować; alert podaje też siłę sygnału.
- Radio przeskakuje po kanałach: kanał 6 jest słuchany przez ok. jedną trzecią czasu, każdy
  z pozostałych przez ok. 6 %.
- Pobór prądu z włączonym wykrywaniem nie został zmierzony.

## 3. Wykrywanie ataków na WiFi

### Cel

Moduł sam, bez udziału telefonu, rozpoznaje typowe ataki na sieci WiFi w zasięgu i powiadamia o nich
na kanale `NodeCmd`, tak jak o dronach. Używa tego samego nasłuchu co wykrywanie dronów i nadal
niczego nie nadaje.

### Jak to działa

1. Po komendzie `guard on` moduł liczy i analizuje ramki zarządzające WiFi, które i tak odbiera na
   kanałach 1–13.
2. Szuka w nich wzorców ataków. Liczenie odbywa się tam, gdzie ramki przychodzą z radia, więc zalew
   tysięcy ramek nie zajmuje pamięci ani nie przeszkadza wykrywaniu dronów.
3. Gdy rozpozna atak, wysyła **alert**: co się dzieje, której sieci dotyczy, na jakim kanale i z jaką
   siłą sygnału. Trwający atak przypomina co 5 minut, a po 30 s ciszy przysyła podsumowanie.
4. Działa razem z wykrywaniem dronów i niezależnie od niego: radio słucha, gdy włączona jest choć
   jedna z funkcji.

### Co wykryje, a czego nie

| Atak | Wykrycie | Uwagi |
|---|---|---|
| Wymuszone rozłączanie urządzeń (deauthentication, disassociation) | Tak | Najczęstszy atak; także wstęp do przechwycenia hasła |
| Zalew fałszywych sieci (beacon flood) | Tak | Dziesiątki nowych sieci w kilka sekund albo wiele sieci nadawanych przez jeden nadajnik |
| Podszycie się pod wskazaną sieć (evil twin) | Planowane | Dla sieci z listy pilnowanych |
| Nadajnik odpowiadający na każdą szukaną nazwę (karma) | Tak | Jeden adres pod wieloma nazwami sieci; widać go tylko wtedy, gdy ma komu odpowiadać |
| Znane narzędzia po ich charakterystycznych ramkach | Planowane | |
| Ataki na sieci w paśmie 5 GHz | Nie | Radio tylko 2,4 GHz |
| Podsłuch i inne ataki bierne | Nie | Niczego nie nadają |
| Łamanie WPS, ataki w ramkach danych | Nie | Moduł analizuje tylko ramki zarządzające |
| Zagłuszanie sygnałem niebędącym WiFi | Nie | Nie widać go jako ramek |

### Sterowanie

| ID | Wymaganie | Prio | Status | Uwagi |
|---|---|---|---|---|
| G-01 | `guard on` / `guard off` włącza i wyłącza wykrywanie ataków; `guard` pokazuje stan i liczniki | M | Gotowe | `guard list` pokazuje ataki trwające teraz |
| G-02 | `guard autostart on/off`: start po restarcie, ustawienie zapisane trwale | M | Gotowe | |
| G-03 | Każdy rodzaj wykrywania można wyłączyć osobno, ustawienie zapisane trwale | S | Planowane | Na wypadek fałszywych alarmów w danym otoczeniu |
| G-04 | Działa niezależnie od wykrywania dronów: radio słucha, gdy włączona jest choć jedna z funkcji; wyłączenie jednej nie zatrzymuje drugiej | M | Gotowe | |

### Rozpoznawane ataki

| ID | Wymaganie | Prio | Status | Uwagi |
|---|---|---|---|---|
| G-10 | Seria wymuszonych rozłączeń dotycząca jednej sieci: alert po przekroczeniu progu ramek w krótkim czasie | M | Gotowe | Próg: 10 ramek usłyszanych w 5–10 s; 30 ramek rozłożonych na wiele sieci daje alert „many networks”. Powtórzenia tej samej ramki (ten sam numer kolejny i znacznik powtórzenia) nie liczą się do progu |
| G-11 | Rozłączenie skierowane do wszystkich urządzeń sieci naraz jest zgłaszane przy niższym progu | M | Gotowe | Próg: 4 ramki w 5–10 s |
| G-12 | Zalew fałszywych sieci: alert, gdy w krótkim czasie pojawia się nietypowo dużo nowych sieci | M | Gotowe | Próg: 20 nowych sieci w 5–10 s, po 30 s poznawania otoczenia |
| G-13 | Podszycie się pod pilnowaną sieć: ta sama nazwa z nieznanego adresu nadajnika albo ze słabszym zabezpieczeniem niż zapamiętane | M | Planowane | Wymaga listy pilnowanych (G-20…G-22) |
| G-14 | Nadajnik odpowiadający wieloma różnymi nazwami sieci (karma): alert, gdy jeden adres nadajnika podaje co najmniej 4 różne nazwy sieci w ciągu 60 s | S | Gotowe | Liczone są rozgłoszenia sieci i odpowiedzi na wyszukiwanie; ukryta nazwa się nie liczy. Działa od pierwszej sekundy. Atak trwa, dopóki adres zmienia nazwy. Alert mówi `karma` |
| G-15 | Zalew prób logowania do jednej sieci | C | Planowane | |
| G-16 | Znane narzędzia po charakterystycznych ramkach | S | Planowane | Tabela wzorców w jednym miejscu, jak wzorce dronów |
| G-17 | Zalew rozgłoszeń Bluetooth wywołujących wyskakujące okna parowania | C | Planowane | |
| G-18 | Wiele sieci z jednego nadajnika: alert, gdy co najmniej 10 różnych sieci słyszanych w ciągu ok. 10 s niesie w rozgłoszeniach ten sam zegar | S | Gotowe | Działa od pierwszej sekundy, także dla zalewu trwającego już przy włączeniu `guard` i dla list krótszych niż 20 sieci. Alert mówi `from one transmitter` |

### Pilnowane sieci

| ID | Wymaganie | Prio | Status | Uwagi |
|---|---|---|---|---|
| G-20 | `guard scan` pokazuje sieci słyszane teraz: nazwa, kanał, siła sygnału, czy zabezpieczona | M | Planowane | |
| G-21 | `guard watch <n>` dodaje sieć z tej listy do pilnowanych razem ze wszystkimi jej nadajnikami słyszanymi w tej chwili; `guard watch` pokazuje listę, `guard unwatch <n>` usuwa | M | Planowane | |
| G-22 | Lista pilnowanych jest zapamiętana i przetrwa restart oraz zanik zasilania | M | Planowane | |

### Alerty i dziennik

| ID | Wymaganie | Prio | Status | Uwagi |
|---|---|---|---|---|
| G-30 | Alert mówi: rodzaj ataku, nazwa i adres sieci, kanał, liczba ramek, siła sygnału | M | W budowie | Na razie bez nazwy sieci. Przy rozłączeniach podaje też kierunek ramek (`from the network`, `from devices`, `both ways`) i kod przyczyny |
| G-31 | Po ustaniu ataku przychodzi podsumowanie: czas trwania, łączna liczba ramek, najsilniejszy sygnał | M | Gotowe | Po 30 s ciszy |
| G-32 | Trwający atak nie zasypuje alertami: przypomnienie co 5 minut; wspólny limit 6 alertów na minutę z wykrywaniem dronów | M | Gotowe | Przypomnienie sprawdzone tylko w testach na PC |
| G-33 | `guard log` pokazuje ostatnie zdarzenia; dziennik przetrwa restart | S | Planowane | |
| G-34 | Alert pokazuje się na ekranie OLED jak alerty dronów | M | Gotowe | |

Przykłady:

```
node: WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 14 frames in 2 s, both ways, reason 7, rssi -48
node: WIFI ATTACK over: deauth flood on 02:47:55:41:52:44 ch 6, lasted 11s, 80 frames, from the network, reason 7, strongest rssi -50
node: WIFI ATTACK: network flood, 28 new networks in 3 s, mostly ch 11, rssi -40, e.g. "TEST-FLOOD-026"
node: WIFI ATTACK over: network flood, lasted 24s, 60 networks, mostly ch 11, strongest rssi -39
node: WIFI ATTACK: network flood, 12 networks from one transmitter, ch 11, rssi -36, e.g. "TEST-FLOOD-003"
node: WIFI ATTACK over: network flood, lasted 29s, 60 networks from one transmitter, ch 6, strongest rssi -48
node: WIFI ATTACK: karma, 02:47:55:43:00:01 gives 5 network names, ch 6, rssi -52, e.g. "TEST-KARMA-05", "TEST-KARMA-04"
node: WIFI ATTACK over: karma, 02:47:55:43:00:01, lasted 17s, 12 network names, ch 6, strongest rssi -50
```

Jak działa rozpoznanie jednego nadajnika (G-18): każde rozgłoszenie sieci niesie zegar swojego
nadajnika. Niezależne punkty dostępu mają każdy własny zegar, a jedno urządzenie udające wiele sieci
ma jeden wspólny – na układach ESP32, na których działa wiele takich narzędzi, zegar wpisuje sam
układ, niezależnie od tego, co przygotował program. Pomiar: sieci jednego nadajnika zgadzają się co
do mikrosekundy; najbliższe sobie prawdziwe sieci różniły się o 8 ms. `guard` pokazuje w stanie,
ile sieci najwięcej dzieli teraz jeden zegar (`most sharing a clock: 3`).

Jak działa rozpoznanie karmy (G-14): urządzenia szukają znanych sobie sieci, wołając je po nazwie.
Zwykły punkt dostępu odpowiada tylko na swoją nazwę. Nadajnik „karma” odpowiada na każdą, żeby
urządzenie połączyło się z nim samo – z jednego adresu wychodzą więc odpowiedzi z coraz to inną
nazwą. Pomiar w zwykłym otoczeniu (5 minut, 7 nadajników, 185 odpowiedzi): każdy nadajnik podawał
dokładnie jedną nazwę. Odpowiedzi na wyszukiwanie trafiają też do tabeli sieci i do rozpoznania
jednego nadajnika (G-18), więc karma zmieniająca adres z każdą nazwą jest zgłaszana jako zalew
sieci z jednego nadajnika.

### Wymagania ogólne

| ID | Wymaganie | Prio | Status | Uwagi |
|---|---|---|---|---|
| G-40 | Moduł wyłącznie odbiera, także przy wykrywaniu ataków | M | Gotowe | |
| G-41 | Zalew ramek nie pogarsza wykrywania dronów | M | Gotowe | Próba: 300 ramek/s na kanale 6 razem z dronem testowym – oba alerty, kolejka ramek dronów najwyżej 5 z 256 |
| G-42 | Tabele w pamięci zewnętrznej; wolna pamięć wewnętrzna w wersji Bluetooth nie spada poniżej 40 kB | M | Gotowe | Tabela 1024 sieci zajmuje 16 kB pamięci zewnętrznej |
| G-43 | Logika niezależna od sprzętu, z testami na PC, w tym testem losowymi danymi | M | W budowie | Rośnie razem z kolejnymi rodzajami ataków |
| G-44 | Próba fałszywych alarmów: noc pracy w zwykłym otoczeniu bez alertów albo z alertami, które da się wyjaśnić | M | Planowane | |

### Znane ograniczenia

- Radio przeskakuje po kanałach, więc słyszy część ramek: atak ciągły jest zauważany w ciągu kilku
  sekund, pojedyncze rzadkie ramki mogą umknąć. Kanał podany w alercie to kanał najgłośniejszego
  odbioru i z bliska bywa przesunięty o jeden.
- Nie da się wskazać, gdzie jest atakujący – jest tylko siła sygnału.
- Router potrafi sam rozłączyć urządzenie kilkoma ramkami; progi są dobrane tak, żeby tego nie
  zgłaszać, ale fałszywy alert jest możliwy.
- Zalew fałszywych sieci rozpoznawany po liczbie nowych sieci (G-12): w ruchu przez miasto nowe
  sieci pojawiają się cały czas i próg może zostać przekroczony bez ataku; zalew ze stałej listy, który
  trwał już w chwili włączenia `guard`, zostanie wzięty za otoczenie; stała lista krótsza niż 20 sieci
  nie przekracza progu. Rozpoznanie po wspólnym zegarze (G-18) tych ograniczeń nie ma, ale zostało
  sprawdzone tylko dla nadajnika na ESP32; dla narzędzi na innym sprzęcie zostaje G-12.
- G-18: punkt dostępu ogłaszający 10 lub więcej sieci z jednego radia zostałby zgłoszony jako zalew;
  narzędzie, które każdej fałszywej sieci wpisuje inny, biegnący zegar, nie zostanie tak rozpoznane.
- G-14: nadajnik „karma” odzywa się tylko wtedy, gdy jakieś urządzenie w pobliżu szuka sieci, a radio
  przeskakujące po kanałach słyszy część jego odpowiedzi – do alertu potrzeba czterech różnych nazw
  usłyszanych w minucie, więc przy małym ruchu atak może pozostać niezauważony. Zgłaszany jest jeden
  taki adres naraz (następny po zakończeniu pierwszego), śledzonych jest sześć. Punkt dostępu, który
  pod jednym adresem podaje cztery lub więcej nazw sieci, zostałby zgłoszony jako karma.
- Sprawdzane wyłącznie z nadajnikiem testowym, nie z prawdziwymi narzędziami ataku.

## 4. Zasilanie bateryjne (planowane)

Urządzenie ma być przenośne: podstawą jest akumulator, a panel słoneczny tylko dodatkiem. Płytka ma
złącze akumulatora i ładowarkę ok. 0,5 A, ale nie ma zabezpieczenia ogniwa ani odcięcia przy niskim
napięciu. Pobór prądu firmware nie został jeszcze zmierzony; szacunek z karty katalogowej to ok.
130 mA przy włączonym wykrywaniu.

| ID | Wymaganie | Prio | Status |
|---|---|---|---|
| Z-01 | Co najmniej 24 h ciągłej pracy z włączonym wykrywaniem na jednym ładowaniu, także przy −10 °C i po dwóch latach używania akumulatora | M | Planowane |
| Z-02 | Pobór prądu jest zmierzony w trybach: wykrywanie włączone, wyłączone, z GNSS i bez, z ekranem i bez; z wyniku wynika pojemność akumulatora | M | Planowane |
| Z-03 | Akumulator ma własne zabezpieczenie: zwarcie, nadmierny prąd, nadmierne rozładowanie i przeładowanie | M | Planowane |
| Z-04 | Rozładowanie nie kończy się pętlą restartów ani utratą danych: poniżej progu napięcia moduł porządnie kończy pracę i nie wstaje, dopóki napięcie nie wróci powyżej wyższego progu | M | Planowane |
| Z-05 | Przed wyłączeniem moduł zapisuje dziennik i wysyła alert o niskim stanie akumulatora; wcześniej ostrzega przy dwóch poziomach | M | Planowane |
| Z-06 | `status` pokazuje stan akumulatora: napięcie, szacunkowy procent i szacunkowy pozostały czas pracy | S | Planowane |
| Z-07 | Urządzenie pracuje normalnie w trakcie ładowania | M | Planowane |
| Z-08 | Ładowanie z USB-C ładowarką wbudowaną w urządzenie (gotowy moduł); pełne ładowanie w ok. 8 h | M | Planowane |
| Z-09 | Panel słoneczny z wyjściem USB może doładowywać urządzenie w terenie; nie jest liczony do Z-01 | C | Planowane |
| Z-10 | Akumulator nie jest ładowany poniżej 0 °C: blokada sprzętowa z czujnikiem temperatury na akumulatorze | M | Planowane |
| Z-11 | Urządzenie da się wyłączyć tak, żeby nie rozładowywało akumulatora podczas przechowywania | S | Planowane |
| Z-12 | Zanik i powrót zasilania nie gubią danych: dziennik, ustawienia i lista pomijanych zostają | M | Planowane |

Z-12 jest już spełnione dla danych wykrywania dronów (sprawdzone odłączeniem zasilania).

## 5. Narzędzia testowe

Nie są częścią firmware. Powstały po to, żeby sprawdzać odbiór bez drona i bez prawdziwego ataku.
Opis użycia: [../tools/README.md](../tools/README.md).

| ID | Wymaganie | Prio | Status | Uwagi |
|---|---|---|---|---|
| T-01 | Nadajnik testowy na drugim Heltec V4: osobny, mały program nadający Remote ID jako WiFi Beacon, WiFi NAN i Bluetooth 4, z symulowanym lotem wokół zadanej pozycji | M | Gotowe | |
| T-02 | Nadajnik testowy Bluetooth 4 na komputerze, do szybkich prób | S | Gotowe | |
| T-03 | Test „możliwego drona”: punkt dostępu z komputera o nazwie sieci pasującej do wzorca drona | S | Gotowe | |
| T-04 | Nadajniki używają jawnie testowego identyfikatora (`TEST-…`) i działają tylko na czas prób | M | Gotowe | Nadajnik niczego nie nadaje bez komendy `start` i sam kończy po zadanym czasie |
| T-06 | Nadajnik testowy potrafi udawać sieć drona: ogłasza sieć o zadanej nazwie i prefiksie adresu, także z ukrytą nazwą | M | Gotowe | |
| G-50 | Nadajnik testowy nadaje ramki testowe ataków: rozłączenia, zalew sieci, sieć o nazwie pilnowanej, odpowiedzi „karma” | M | W budowie | Gotowe: rozłączenia, zalew sieci i odpowiedzi „karma” (12 nazw `TEST-KARMA-…` z jednego zmyślonego adresu, do zmyślonego urządzenia). Ramki dotyczą wyłącznie zmyślonych sieci, do których nikt nie jest podłączony |
| G-51 | Sieć testowa do pilnowania: punkt dostępu z komputera | S | Planowane | Narzędzie już jest (`tools/hotspot.ps1`) |

## Poza zakresem

- odbiór w pasmach innych niż 2,4 GHz (5 GHz, 5,8 GHz FPV, ELRS) – wymaga dodatkowego sprzętu,
- lokalizowanie nadajnika i jakiekolwiek przeciwdziałanie,
- analiza ramek danych WiFi,
- funkcje, które aplikacja MeshCore już ma (diagnostyka sieci MeshCore, lista kontaktów itp.).
