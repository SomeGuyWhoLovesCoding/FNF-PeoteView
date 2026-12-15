@echo off
setlocal
pushd "%~dp0.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cl /nologo /std:c++17 /O2 /EHsc /W4 /DCHART_FILE_TEST /DCHART_FILE_NO_TRANSPILER /I"src\underlying\data\chart" /c "src\underlying\data\chart\chart_file_core.cpp" /Fo:"fvc-tests\core_probe.obj"
set RC=%ERRORLEVEL%
popd
exit /b %RC%
