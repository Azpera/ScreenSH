# ScreenSH

Lekka aplikacja działająca w zasobniku systemowym (tray) Windows do robienia zrzutów wybranego obszaru ekranu.

- **PrtScn** – zaznacz myszą fragment ekranu (podgląd przyciemnia cały pulpit, działa także na wielu monitorach)
- **ESC** – anuluj zaznaczanie
- zrzut jest zapisywany jako PNG w `%USERPROFILE%\Zrzuty ekranu` i **automatycznie kopiowany do schowka**
- program działa w tle – ikona przy zegarze, menu po kliknięciu prawym przyciskiem
- opcjonalny autostart po starcie Windows (Ustawienia → Uruchamiaj po starcie systemu)

Nie ma zewnętrznych zależności – program korzysta wyłącznie z WinAPI i GDI+, które są częścią Windows.

## Wymagania

- Windows 10 lub 11 (64-bit)
- **Visual Studio** (2019, 2022 lub nowszy) albo **Build Tools for Visual Studio** z komponentem **„Desktop development with C++”** (MSVC + Windows SDK)
- Git (opcjonalnie, do sklonowania repozytorium)

## Pliki projektu

| Plik | Opis |
|------|------|
| `ScreenSH.cpp` | kod źródłowy aplikacji (C++17, WinAPI + GDI+) |
| `ScreenSH.rc` | plik zasobów – łączy ikonę z programem |
| `ScreenSH.ico` | ikona aplikacji (rozmiary 16–256 px) |
| `build.bat` | skrypt budowania dla kompilatora MSVC |

## Kompilacja

### Metoda 1 – `build.bat` (zalecana)

1. Sklonuj repozytorium albo pobierz je jako ZIP:

   ```bat
   git clone https://github.com/<nazwa-uzytkownika>/ScreenSH.git
   cd ScreenSH
   ```

2. Uruchom skrypt – dwuklik w `build.bat` albo wpisanie w wierszu poleceń:

   ```bat
   build.bat
   ```

   Skrypt sam znajduje kompilator MSVC (przez `vswhere`), więc nie trzeba otwierać „Developer Command Prompt”. Najpierw kompilowane są zasoby (`rc`), potem program (`cl`).

3. Gotowy plik pojawi się obok skryptu: **`ScreenSH.exe`**.

### Metoda 2 – ręcznie w „Developer Command Prompt for VS”

Otwórz *x64 Native Tools Command Prompt for VS*, przejdź do katalogu projektu i wykonaj:

```bat
rc /nologo ScreenSH.rc
cl /nologo /std:c++17 /utf-8 /EHsc /O2 /DUNICODE /D_UNICODE ScreenSH.cpp ScreenSH.res /Fe:ScreenSH.exe /link /SUBSYSTEM:WINDOWS
del ScreenSH.obj ScreenSH.res
```

> Flaga `/utf-8` jest wymagana, bo kod zawiera polskie znaki w tekstach.

### Metoda 3 – MinGW-w64 (g++)

```bat
windres ScreenSH.rc -O coff -o ScreenSH.res
g++ -std=c++17 -municode -O2 -mwindows ScreenSH.cpp ScreenSH.res -o ScreenSH.exe -lgdiplus -lgdi32 -luser32 -lshell32 -lole32 -luuid -lmsimg32 -ladvapi32 -static
```

> Flaga `-municode` jest potrzebna, bo punktem wejścia jest `wWinMain`.

## Uruchomienie

- Dwukrotnie kliknij `ScreenSH.exe`. Ikona pojawi się w zasobniku systemowym, przy zegarze (w razie potrzeby rozwiń „Pokaż ukryte ikony”).
- **PrtScn** – rozpocznij zaznaczanie, **ESC** – anuluj.
- **Prawy przycisk** na ikonie – menu: zrób zrzut, otwórz folder, ustawienia, zakończ.
- **Dwuklik** na ikonie – zrób zrzut.
- Jednocześnie może działać tylko jedna instancja programu.

## Ustawienia

W menu trayu: **Ustawienia → Uruchamiaj po starcie systemu**. Opcja zapisuje wpis w `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`, więc nie wymaga uprawnień administratora. Autostart można też wyłączyć w *Menedżerze zadań → Autostart*.

## Rozwiązywanie problemów

**„Nie znaleziono kompilatora MSVC (cl.exe)”** – zainstaluj Visual Studio albo Build Tools z komponentem „Desktop development with C++”.

**Komunikat, że nie udało się zarejestrować klawisza Print Screen** – Windows przechwytuje PrtScn dla Narzędzia wycinania. Wyłącz to w *Ustawienia → Ułatwienia dostępu → Klawiatura → „Użyj przycisku PRINT SCREEN, aby otworzyć wycinanie ekranu”*. Do tego czasu zrzut można zrobić z menu trayu.

**Po przebudowie nie widać nowej ikony** – Eksplorator mógł zapamiętać starą ikonę. Zrestartuj Eksplorator Windows albo wyloguj się i zaloguj ponownie.

**„ScreenSH już działa”** – program jest już uruchomiony. Sprawdź zasobnik systemowy.

## Gdzie trafiają zrzuty

`%USERPROFILE%\Zrzuty ekranu\Screenshot_RRRR-MM-DD_GG-MM-SS-ms.png`, np. `C:\Users\<użytkownik>\Zrzuty ekranu\`.
