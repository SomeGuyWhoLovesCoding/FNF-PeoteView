@echo off
setlocal
pushd "%~dp0.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cl /nologo /std:c++17 /O2 /EHsc /D_CRT_SECURE_NO_WARNINGS /I"src\underlying\data\chart" /Fo:.freebuff\range_fields.obj /Fe:.freebuff\range_fields.exe .freebuff\range_fields.cpp /link psapi.lib
if errorlevel 1 exit /b 1
.freebuff\range_fields.exe
set RC=%ERRORLEVEL%
popd
exit /b %RC%
