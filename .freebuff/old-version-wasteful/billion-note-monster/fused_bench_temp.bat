@echo off
setlocal
pushd "%~dp0..\.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /O2 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /I"src\underlying\data\chart" /Fo:.freebuff\billion-note-monster\fused_bench_temp.obj /Fe:.freebuff\billion-note-monster\fused_bench_temp.exe .freebuff\billion-note-monster\fused_bench_temp.cpp
if errorlevel 1 exit /b 1
.freebuff\billion-note-monster\fused_bench_temp.exe
popd
