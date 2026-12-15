@echo off
setlocal
pushd "%~dp0.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cl /nologo /std:c++17 /O2 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /DCHART_FILE_TEST /I"src\underlying\data\chart" /I"src\underlying\data\chart\include" /c "src\underlying\data\chart\chart_file.cpp" /Fo:"fvc-tests\chart_file_full.obj"
set RC=%ERRORLEVEL%
popd
exit /b %RC%
