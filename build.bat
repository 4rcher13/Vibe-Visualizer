@echo off
setlocal enabledelayedexpansion

echo ============================================
echo   Compilando Vibe-Visualizer
echo ============================================

:: 1. Compilar Modulo Nativo de Metadatos (C++/WinRT DLL con MSVC)
where cl.exe >nul 2>&1
if %ERRORLEVEL% equ 0 goto compile_helper

if exist "C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Auxiliary\Build\vcvars64.bat" (
    call "C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
    goto compile_helper
)

for /f "usebackq delims=" %%I in (`powershell -NoProfile -Command "& (Join-Path '%ProgramFiles(x86)%' 'Microsoft Visual Studio\Installer\vswhere.exe') -latest -prerelease -property installationPath"`) do (
    if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" (
        call "%%I\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
        goto compile_helper
    )
)

echo [ERROR] Compilador MSVC no encontrado. Se requiere MSVC para compilar media_helper.dll.
exit /b 1

:compile_helper
echo [..] Compilando modulo nativo de metadatos (media_helper.dll)...
cl.exe /nologo /EHsc /std:c++20 /O1 /Os /GL /DNDEBUG /LD src\media_helper.cpp /Fe:media_helper.dll /Fo:media_helper.obj /link /LTCG /OPT:REF /OPT:ICF windowsapp.lib
if %ERRORLEVEL% neq 0 (
    echo [ERROR] Error al compilar media_helper.dll.
    exit /b 1
)
if exist media_helper.obj del media_helper.obj
if exist media_helper.lib del media_helper.lib
if exist media_helper.exp del media_helper.exp
echo [OK] Modulo nativo compilado: media_helper.dll

:: 2. Compilar Visualizador Principal (GCC UCRT64)
set "PATH=C:\msys64\ucrt64\bin;C:\msys64\usr\bin;%PATH%"

echo [..] Compilando visualizador principal (visualizador.exe)...
gcc -Os -s -Isrc src\visualizer.c src\audio_capture.c src\render.c src\fft.c src\window.c src\metadata.c -o visualizador.exe -lole32 -lm

if %ERRORLEVEL% equ 0 (
    echo [OK] Compilacion exitosa: visualizador.exe
) else (
    echo [ERROR] Error durante la compilacion de visualizador.exe.
    exit /b 1
)

echo ============================================
