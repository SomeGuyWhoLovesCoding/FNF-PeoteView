@echo off
setlocal
pushd "%~dp0..\.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /O2 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /DCHART_FILE_TEST /DCHART_FILE_NO_TRANSPILER /I"src\underlying\data\chart" /Fo:.freebuff\billion-note-monster\find_bench_temp.obj /Fe:.freebuff\billion-note-monster\find_bench_temp.exe .freebuff\billion-note-monster\find_bench_temp.cpp /link psapi.lib
if errorlevel 1 exit /b 1
.freebuff\billion-note-monster\find_bench_temp.exe %*
set RC=%ERRORLEVEL%
popd
exit /b %RC%
