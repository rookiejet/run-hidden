@echo off
rem Build run-hidden.exe and tests\helper.exe with MSVC. Uses an already
rem initialized developer environment if INCLUDE is set, otherwise locates
rem vcvars64.bat from a Visual Studio or Build Tools installation.

setlocal enabledelayedexpansion

where cl >nul 2>&1
if errorlevel 1 (
    set "VARS="
    for %%R in ("%ProgramFiles(x86)%\Microsoft Visual Studio" "%ProgramFiles%\Microsoft Visual Studio") do (
        for /f "delims=" %%D in ('where /r "%%~R" vcvars64.bat 2^>nul') do set "VARS=%%D"
    )
    if not defined VARS (
        echo could not find vcvars64.bat - run from a VS developer prompt
        exit /b 1
    )
    call "!VARS!" >nul
)

cl /nologo /O2 /W4 /MT /std:c11 run-hidden.c /Fe:run-hidden.exe
if errorlevel 1 exit /b 1

cl /nologo /O2 /W4 /MT /std:c11 tests\helper.c /Fe:tests\helper.exe
if errorlevel 1 exit /b 1

echo MSVC build OK
