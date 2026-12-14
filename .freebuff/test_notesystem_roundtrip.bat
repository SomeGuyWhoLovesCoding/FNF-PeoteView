@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "F:\jerem\Downloads+\FNF-PeoteView"
cl /nologo /std:c++17 /O2 /EHsc /I"F:\jerem\Downloads+\FNF-PeoteView\src\underlying\data\chart" ".freebuff\test_notesystem_roundtrip.cpp" /Fe:".freebuff\test_notesystem_roundtrip.exe" /link psapi.lib
