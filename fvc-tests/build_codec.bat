@echo off
setlocal
pushd "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
  echo Could not initialize the Visual Studio x64 environment.
  exit /b 1
)
cl /nologo /std:c++17 /O2 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /I"..\src\underlying\data\chart" test_fvc6_codec.cpp /Fe:test_fvc6_codec.exe /link psapi.lib
if errorlevel 1 exit /b 1
.\test_fvc6_codec.exe
set RC=%ERRORLEVEL%
popd
exit /b %RC%
