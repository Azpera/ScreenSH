@echo off
rem ============================================================
rem  Budowanie ScreenSH.exe - Visual Studio 2017+ / Build Tools
rem  Skrypt sam znajdzie kompilator MSVC, wiec mozna uruchomic
rem  go z dowolnego wiersza polecen.
rem ============================================================
setlocal
cd /d "%~dp0"

where cl >nul 2>nul
if not errorlevel 1 goto build

call :find_vs
if not defined VSDIR goto no_vs
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 >nul
where cl >nul 2>nul
if errorlevel 1 goto no_vs

:build
echo [1/2] Kompilacja zasobow (ikona)...
rc /nologo ScreenSH.rc
if errorlevel 1 goto fail_rc

echo [2/2] Kompilacja programu...
cl /nologo /std:c++17 /utf-8 /EHsc /O2 /W3 /DUNICODE /D_UNICODE ScreenSH.cpp ScreenSH.res /Fe:ScreenSH.exe /link /SUBSYSTEM:WINDOWS
if errorlevel 1 goto fail_cl

del /q ScreenSH.obj ScreenSH.res 2>nul
echo.
echo Gotowe: %~dp0ScreenSH.exe
pause
exit /b 0

:no_vs
echo.
echo Nie znaleziono kompilatora MSVC (cl.exe).
echo Zainstaluj Visual Studio lub Build Tools z komponentem "Desktop development with C++".
pause
exit /b 1

:fail_rc
echo.
echo BLAD: kompilacja zasobow ScreenSH.rc / ScreenSH.ico.
pause
exit /b 1

:fail_cl
echo.
echo BLAD: kompilacja ScreenSH.cpp.
pause
exit /b 1

:find_vs
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" exit /b 0
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
exit /b 0
