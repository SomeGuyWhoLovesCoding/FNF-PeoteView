@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" > fvc-tests\vcvars.log 2>&1
cd /d "F:\jerem\Downloads+\FNF-PeoteView"
cl /nologo /std:c++17 /O2 /EHsc /W4 /I"src\underlying\data\chart\include" fvc-tests\debug_spam.cpp src\underlying\data\chart\shard_encode.cpp src\underlying\data\chart\shard_decode.cpp /Fe:fvc-tests\debug_spam.exe
if not "%ERRORLEVEL%"=="0" exit /b 1
fvc-tests\debug_spam.exe
