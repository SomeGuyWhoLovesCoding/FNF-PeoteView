@echo off
setlocal
pushd "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if not "%ERRORLEVEL%"=="0" (
  echo Could not initialize the Visual Studio x64 environment.
  exit /b 1
)

cl /nologo /std:c++17 /O2 /EHsc /W4 /I"..\include" test_chart_format.cpp "..\shard_encode.cpp" "..\shard_decode.cpp" /Fe:test_chart_format.exe
if not "%ERRORLEVEL%"=="0" exit /b 1

cl /nologo /std:c++17 /O2 /EHsc /W4 /I".." /I"..\include" test_note_tools.cpp "..\shard_encode.cpp" "..\shard_decode.cpp" /Fe:test_note_tools.exe
if not "%ERRORLEVEL%"=="0" exit /b 1

cl /nologo /std:c++17 /O2 /EHsc /W4 /DFVC_EDIT_NO_SSE2 /I".." /I"..\include" test_note_tools.cpp "..\shard_encode.cpp" "..\shard_decode.cpp" /Fe:test_note_tools_scalar.exe
if not "%ERRORLEVEL%"=="0" exit /b 1

cl /nologo /std:c++17 /O2 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /DCHART_FILE_TEST /I".." /I"..\include" /c "..\chart_file.cpp" /Fo:chart_file_sendoff.obj
if not "%ERRORLEVEL%"=="0" exit /b 1

.\test_chart_format.exe
if not "%ERRORLEVEL%"=="0" exit /b 1
.\test_note_tools.exe
if not "%ERRORLEVEL%"=="0" exit /b 1
.\test_note_tools_scalar.exe
if not "%ERRORLEVEL%"=="0" exit /b 1
echo ALL SEND-OFF TESTS PASSED
popd
exit /b 0
