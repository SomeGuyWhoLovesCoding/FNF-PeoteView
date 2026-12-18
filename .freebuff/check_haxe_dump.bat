@echo off
setlocal
pushd "%~dp0.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cl /nologo /std:c++17 /O2 /EHsc .freebuff\check_haxe_dump.cpp /Fo:.freebuff\check_haxe_dump.obj /Fe:.freebuff\check_haxe_dump.exe
if errorlevel 1 exit /b 1
.freebuff\check_haxe_dump.exe
set RC=%ERRORLEVEL%
popd
exit /b %RC%
