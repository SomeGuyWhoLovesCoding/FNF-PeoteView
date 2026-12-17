@echo off
setlocal
pushd "%~dp0.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cl /nologo /std:c++17 /O2 /EHsc /D_CRT_SECURE_NO_WARNINGS /I"src\underlying\data\chart" .freebuff\legacyprobe.cpp /Fe:.freebuff\legacyprobe.exe
if errorlevel 1 exit /b 1
.freebuff\legacyprobe.exe
popd
