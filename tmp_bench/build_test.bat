@echo off
rem Build one of the core test suites with MSVC: build_test.bat <source.cpp> <out.exe>
setlocal
set "VCVARS="
for /d %%d in ("C:\Program Files\Microsoft Visual Studio\2022\*") do (
  if exist "%%d\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%d\VC\Auxiliary\Build\vcvars64.bat"
)
if not defined VCVARS (
  echo Visual C++ tools not found.
  exit /b 1
)
call "%VCVARS%" >nul
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /O2 /EHsc /W0 /wd4996 ^
  /I"F:\jerem\Downloads+\FNF-PeoteView\src\underlying\data\chart" ^
  /I"F:\jerem\Downloads+\FNF-PeoteView\src\underlying\data\chart\include" ^
  /Fe:"%~dp0%~2" "%~1"
exit /b %errorlevel%
