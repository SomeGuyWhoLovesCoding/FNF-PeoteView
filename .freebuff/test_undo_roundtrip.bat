@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "F:\jerem\Downloads+\FNF-PeoteView"
cl /nologo /std:c++17 /O2 /EHsc /DCHART_FILE_TEST /I"F:\jerem\Downloads+\FNF-PeoteView\src\underlying\data\chart" ".freebuff\test_undo_roundtrip.cpp" /Fe:".freebuff\test_undo_roundtrip.exe" /link psapi.lib
