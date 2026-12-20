@echo off
setlocal
pushd "%~dp0.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /O2 /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS /I"src\underlying\data\chart" /Fo:.freebuff\soa_stats.obj /Fe:.freebuff\soa_stats.exe .freebuff\soa_stats.cpp /link psapi.lib
if errorlevel 1 exit /b 1
.freebuff\soa_stats.exe
set RC=%ERRORLEVEL%
popd
exit /b %RC%
