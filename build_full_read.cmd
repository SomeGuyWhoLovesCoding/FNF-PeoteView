@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cd /d "F:\jerem\Downloads+\FNF-PeoteView"
cl /nologo /EHsc /std:c++17 /O2 /D_CRT_SECURE_NO_WARNINGS /I src\underlying\data\chart /I src\underlying\data\chart\include core_full_read_test.cpp /Fe:core_full_read_test.exe /Fo:core_full_read_test.obj /link psapi.lib
exit /b %errorlevel%
