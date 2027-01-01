@echo off
rem Builds the SNES core host test harness with MSVC (run from this directory).
rem Object files go to obj\, the executable to bin\.
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (
  echo vcvars64.bat not found
  exit /b 2
)
if not exist bin mkdir bin
if not exist obj mkdir obj
set CORE=..\..\core\snes
set EXTRA=
rem build.cmd trace  -> also enables the CPU/bus tracing options (-t / -wr)
if "%~1"=="trace" set EXTRA=/DSNES_CPU_TRACE /DSNES_BUS_TRACE
set CFLAGS=/nologo /W3 /std:c17 /O2 /D_CRT_SECURE_NO_WARNINGS %EXTRA% /I"%CORE%" /c

cl %CFLAGS% /Fo"obj\main.obj" main.c || exit /b 1
cl %CFLAGS% /Fo"obj\snes.obj" "%CORE%\snes.c" || exit /b 1
cl %CFLAGS% /Fo"obj\cpu65816.obj" "%CORE%\cpu65816.c" || exit /b 1
cl %CFLAGS% /Fo"obj\snes_ppu.obj" "%CORE%\snes_ppu.c" || exit /b 1
cl %CFLAGS% /Fo"obj\spc700.obj" "%CORE%\spc700.c" || exit /b 1
cl %CFLAGS% /Fo"obj\s_dsp.obj" "%CORE%\s_dsp.c" || exit /b 1

cl /nologo /Fe"bin\snestest.exe" obj\main.obj obj\snes.obj obj\cpu65816.obj obj\snes_ppu.obj obj\spc700.obj obj\s_dsp.obj
echo EXIT=%ERRORLEVEL%
endlocal
