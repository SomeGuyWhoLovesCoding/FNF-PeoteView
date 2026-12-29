@echo off
setlocal
pushd "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (
  echo Could not initialize the Visual Studio x64 environment.
  popd
  exit /b 1
)
cl /nologo /std:c++17 /O2 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /I"..\src\underlying\data\chart" simulate_spam_jack.cpp "..\src\underlying\data\chart\shard_encode.cpp" "..\src\underlying\data\chart\shard_decode.cpp" /Fe:simulate_spam_jack.exe /link psapi.lib
if errorlevel 1 (
  popd
  exit /b 1
)
.\simulate_spam_jack.exe "..\bin\windows\bin\assets\songs\termination\chart.json"
set RC=%ERRORLEVEL%
popd
exit /b %RC%
