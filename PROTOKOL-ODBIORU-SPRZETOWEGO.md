# Protokół odbioru sprzętowego odbiornika IoT

**Stan formularza 30 listopada 2026 r. — do wykonania.** Protokół dotyczy jednego egzemplarza sterownika i jednego toru wykonawczego na odseparowanym stanowisku. Mierzone są wyjście audio, rzeczywisty sygnał sterujący PTT oraz zadziałanie niezależnego ogranicznika. Właściciel stanowiska odłącza tor od nagłośnienia publicznego i potwierdza gotowość obciążenia testowego.

## Identyfikacja próby

| Pole | Wpis wykonawcy |
|---|---|
| Miejsce, data, godziny ze strefą, wykonawca i osoba odbierająca | … |
| Model, numer ewidencyjny lub seryjny, rewizja sprzętu i firmware | … |
| Odbiornik Python lub C, wersja obrazu, tag i pełny SHA aplikacji | … |
| Typ adaptera, wersja, fizyczny punkt LINE OUT i punkt pomiaru PTT | … |
| Funkcje wyjścia, kanał audio, spodziewany poziom i stan spoczynkowy PTT | … |
| Ogranicznik sprzętowy, monitorowany tor, nastawa, miejsce pomiaru fizycznego odcięcia | … |
| Feed laboratoryjny, profil i słownik, TERC punktu, identyfikator klucza testowego, źródło czasu | … |
| Pakiet sygnałów, SHA-256 manifestu i plików alarmu oraz odwołania | … |
| Rejestrator lub oscyloskop, identyfikator przyrządu, zakres, jednostka, rozdzielczość i niepewność pomiaru | … |
| Dokumentacja producenta (DTR), wersja karty konfiguracji i uzgodnione kryteria | … |
| Potwierdzenie izolacji, obciążenie testowe, osoba odpowiedzialna za stanowisko | … |

Jeżeli odbiornik Python wyzwala urządzenie oddzielnym wejściem, wskaż także to wejście i wyjście urządzenia realizującego program. Zapisz, czy urządzenie reaguje na impuls, czy na podtrzymanie. Dostosuj punkty pomiaru do tego modelu. [Warianty integracji](MODERNIZACJA.md)

## Kryteria i ślady pomiarowe

Przed próbą wpisz czas nominalny audio **180 s**, dopuszczalną tolerancję ____ s, poziom odniesienia ____ i dopuszczalny zakres ____, wymagane Tpre ____ ms i Tpost ____ ms oraz maksymalny czas do fizycznego odcięcia przez ogranicznik ____ s. Przy wartościach wpisz źródło i warunki pomiaru. Wykorzystaj jeden zegar przyrządu lub udokumentuj synchronizację obu torów. [KG PSP, załącznik Z10, metodyka i próby sygnałów](https://kgpsp.github.io/WYTYCZNE_SOIA/zalaczniki/Z10-TESTY-I-ODBIOR/)

| Polecenie i jego ID | PTT ON | Początek audio | Koniec audio | PTT OFF | Czas audio [s] | Tpre / Tpost [ms] | Czas PTT [s] | Poziom z jednostką / kształt sygnału | Plik śladu |
|---|---|---|---|---|---:|---|---:|---|---|
| START, ID … | … | … | … | … | … | … | … | … | … |
| ALL_CLEAR, ID … | … | … | … | … | … | … | … | … | … |

Tpre wyznacz od załączenia PTT do początku audio, Tpost od końca audio do zwolnienia PTT. Dla sygnału modulowanego wyznacz początek i koniec przez porównanie z nagraniem wzorcowym. Zachowaj pełny ślad każdego cyklu oraz kopertę demo, jej sekwencję i dziennik odpowiadający temu samemu ID.

## Próby

Wynik wypełnij jako „zaliczona”, „niezaliczona” lub „niewykonana”. W ostatniej kolumnie podaj plik dowodu. Przy próbie niewykonanej wpisz przyczynę.

| Próba i warunek | Oczekiwany wynik | Wynik, pomiar i dowód |
|---|---|---|
| Rozruch w stanie spoczynkowym i pobranie pustej koperty | PTT zwolniony, LINE OUT w stanie spoczynkowym. | … |
| Podpisany START dla TERC punktu | Jeden pełny alarm modulowany. Czas audio, poziom, Tpre i Tpost mieszczą się w przyjętych granicach. Po cyklu PTT zwolniony. | … |
| Podpisany ALL_CLEAR w profilu 0.2 dla właściwego TERC, z osobnym ID, bez wcześniejszego START w badanym stanie | Jeden pełny ciągły sygnał odwołania. Zapis potwierdza rozpoczęcie w podpisanym oknie 300 s oraz zwolnienie PTT po cyklu. | … |
| CANCEL_PENDING wskazujący oczekujący START | Po upływie planowanego okna liczba uruchomień wynosi zero. PTT i LINE OUT pozostają w stanie spoczynkowym. | … |
| Restart po zakończeniu ALL_CLEAR i ponowny odbiór tego samego ID w nowszej ważnej kopercie w otwartym oknie | Łącznie jedna emisja dla tego ID. Zapisz czas restartu i wartość sekwencji przed oraz po restarcie. | … |
| Błąd potwierdzenia OFF według procedury diagnostycznej producenta | Dziennik zawiera błąd. Wpisz rzeczywisty stan styku po błędzie. Nowe polecenie pozostaje zablokowane do potwierdzenia bezpiecznego OFF. | … |
| Zadziałanie niezależnego ogranicznika w trybie próby przewidzianym przez producenta | Przyrząd potwierdza fizyczne odcięcie w dopuszczalnym czasie. Wpisz chwilę początku próby, chwilę odcięcia, zmierzony czas oraz stan po przywróceniu układu. | … |

Niepotwierdzone OFF kończy serię emisji do czasu przywrócenia bezpiecznego stanu. Próbę ogranicznika prowadzi operator stanowiska na uzgodnionym obciążeniu z zachowanymi blokadami. Jeżeli DTR nie przewiduje sposobu wymuszenia badanego błędu na stanowisku, odnotuj ograniczenie i uzgodnij metodę z producentem.

## Decyzja dla badanego egzemplarza

| Pole | Wpis wykonawcy lub osoby odbierającej |
|---|---|
| Wynik odbioru badanego toru i uzasadnienie | **Do wykonania** |
| Odstępstwa, próby do powtórzenia i osoba odpowiedzialna | … |
| Nazwy załączników lub miejsce przechowywania śladów i dzienników | … |
| Stan wyjścia po zakończeniu prób, sposób potwierdzenia i godzina | … |
| Wykonał / odebrał, data | … |

Wyniki wcześniejszych prób programowych obu odbiorników są dostępne w [raporcie integracyjnym](WERYFIKACJA.md).
