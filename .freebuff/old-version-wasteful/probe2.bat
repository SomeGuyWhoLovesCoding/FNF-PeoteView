@echo off
setlocal
pushd "%~dp0.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /O2 /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS /I"src\underlying\data\chart" /I"src\underlying\data\chart\include" /Fo:.freebuff\soa_probe2.obj /Fe:.freebuff\soa_probe2.exe .freebuff\soa_probe2.cpp /link psapi.lib >nul
if errorlevel 1 exit /b 1
for %%i in (0 1 2 3 4 5) do .freebuff\soa_probe2.exe %%i 0
popd
exit /b %ERRORLEVEL%
