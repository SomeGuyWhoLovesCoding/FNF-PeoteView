@echo off
setlocal
pushd "%~dp0.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cl /nologo /std:c++17 /O2 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /I"src\underlying\data\chart" /Fo:.freebuff\probe_bwt_time.obj /Fe:.freebuff\probe_bwt_time.exe .freebuff\probe_bwt_time.cpp /link psapi.lib >nul
if errorlevel 1 exit /b 1
.freebuff\probe_bwt_time.exe
popd
