@echo off
rem Build the throwaway read-path bench with MSVC.
setlocal
set "VCVARS="
set "VSWHERE=C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
  for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
  )
)
if not defined VCVARS (
  for /d %%d in ("C:\Program Files\Microsoft Visual Studio\2022\*") do (
    if exist "%%d\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%d\VC\Auxiliary\Build\vcvars64.bat"
  )
)
if not defined VCVARS (
  echo Visual C++ tools not found.
  exit /b 1
)
call "%VCVARS%" >nul
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /O2 /EHsc /W3 ^
  /I"F:\jerem\Downloads+\FNF-PeoteView\src\underlying\data\chart" ^
  /I"F:\jerem\Downloads+\FNF-PeoteView\src\underlying\data\chart\include" ^
  /Fe:noteao_bench.exe "%~dp0noteao_bench.cpp"
exit /b %errorlevel%
