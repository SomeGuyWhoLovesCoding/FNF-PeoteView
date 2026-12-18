@echo off
setlocal
pushd "%~dp0.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cl /nologo /std:c++17 /O2 /EHsc .freebuff\rans_proto.cpp /Fo:.freebuff\rans_proto.obj /Fe:.freebuff\rans_proto.exe
if errorlevel 1 exit /b 1
.freebuff\rans_proto.exe
set RC=%ERRORLEVEL%
popd
exit /b %RC%
