@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cl /nologo /std:c++17 /O2 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /I"src\underlying\data\chart" .freebuff\edit_probe.cpp /Fe:.freebuff\edit_probe.exe /link psapi.lib
if errorlevel 1 exit /b 1
.freebuff\edit_probe.exe
exit /b %ERRORLEVEL%
