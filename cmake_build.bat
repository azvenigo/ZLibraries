@echo off
setlocal enabledelayedexpansion

:: ======================================================
:: Configures the projects, and with -build compiles them. Everything goes into build\.
::   cmake_build.bat all
::   cmake_build.bat reader zfiletool TestApps\CLTest -build
:: ======================================================

if "%~1"=="" (
    echo:
    echo USAGE: cmake_build.bat [all] or [folder1] [folder2]... [-build] [-debug]
    echo Example: cmake_build.bat reader zfiletool TestApps\CLTest -build
    echo Without -build it only makes the solutions, and opens them.
    echo:
    exit /b 1
)

set "BATCH_FOLDER=%~dp0"
set "BUILD_TYPE=Release"
set "DO_BUILD=0"
set "BUILD_ALL=0"
set "TARGETS="

for %%A in (%*) do (
    if /I "%%~A"=="-build" (
        set "DO_BUILD=1"
    ) else if /I "%%~A"=="-debug" (
        set "BUILD_TYPE=Debug"
    ) else if /I "%%~A"=="all" (
        set "BUILD_ALL=1"
    ) else (
        set "TARGETS=!TARGETS! "%%~A""
    )
)

:: "all" is one solution with every project
if "%BUILD_ALL%"=="1" (
    cmake -S "%BATCH_FOLDER%." -B "%BATCH_FOLDER%build"
    if errorlevel 1 (
        echo *** CMake configuration failed ***
        exit /b 1
    )

    if "%DO_BUILD%"=="1" (
        cmake --build "%BATCH_FOLDER%build" --config %BUILD_TYPE% --parallel
        if errorlevel 1 (
            echo *** BUILD FAILED ***
            exit /b 1
        )
    ) else (
        start "" "%BATCH_FOLDER%build"
    )
    exit /b 0
)

for %%i in (%TARGETS%) do (
    call :buildOne "%%~i"
    if errorlevel 1 exit /b 1
)
exit /b 0


:buildOne
set "TARGET=%~1"
set "BUILD_DIR=%BATCH_FOLDER%build\%TARGET%"

if not exist "%BATCH_FOLDER%%TARGET%\CMakeLists.txt" (
    echo *** No project in %TARGET% ***
    exit /b 1
)

echo:
echo ===== %TARGET%
cmake -S "%BATCH_FOLDER%%TARGET%" -B "%BUILD_DIR%"
if errorlevel 1 (
    echo *** CMake configuration failed for %TARGET% ***
    exit /b 1
)

if "%DO_BUILD%"=="1" (
    cmake --build "%BUILD_DIR%" --config %BUILD_TYPE% --parallel
    if errorlevel 1 (
        echo *** BUILD FAILED for %TARGET% ***
        exit /b 1
    )
) else (
    "vs_launcher.exe" "%BUILD_DIR%\%~nx1.slnx"
)
exit /b 0
