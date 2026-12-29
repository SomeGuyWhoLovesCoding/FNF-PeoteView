@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if not "%ERRORLEVEL%"=="0" exit /b 1
cl /nologo /std:c++17 /O2 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /DCHART_FILE_TEST /DCHART_FILE_NO_TRANSPILER /I"src\underlying\data\chart" /I"src\underlying\data\chart\include" /c "src\underlying\data\chart\chart_file_core.cpp" /Fo:"fvc-tests\core_check.obj"
if not "%ERRORLEVEL%"=="0" exit /b 2
cl /nologo /std:c++17 /O2 /EHsc /W4 /I"src\underlying\data\chart\include" /c "src\underlying\data\chart\shard_encode.cpp" /Fo:"fvc-tests\enc_check.obj"
if not "%ERRORLEVEL%"=="0" exit /b 3
cl /nologo /std:c++17 /O2 /EHsc /W4 /I"src\underlying\data\chart\include" /c "src\underlying\data\chart\shard_decode.cpp" /Fo:"fvc-tests\dec_check.obj"
if not "%ERRORLEVEL%"=="0" exit /b 4
echo CORE_AND_CODEC_COMPILE_OK
