@echo off
setlocal
pushd "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (
  echo vcvars failed
  exit /b 1
)
cl /nologo /std:c++17 /O2 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /I"..\src\underlying\data\chart" probe_chart2.cpp "..\src\underlying\data\chart\shard_encode.cpp" "..\src\underlying\data\chart\shard_decode.cpp" /Fe:probe_chart2.exe /link psapi.lib
if errorlevel 1 (
  echo cl failed
  exit /b 1
)
echo running from %CD%
probe_chart2.exe "%~dp0probe_chart.fvc"
echo run rc=%ERRORLEVEL%
popd
