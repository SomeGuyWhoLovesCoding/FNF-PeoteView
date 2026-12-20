@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "%~dp0"
cl /nologo /std:c++17 /O1 /EHsc /D_CRT_SECURE_NO_WARNINGS /I"..\src\underlying\data\chart" dbg_hybrid.cpp /Fe:dbg_hybrid.exe /link psapi.lib
if errorlevel 1 exit /b 1
dbg_hybrid.exe
