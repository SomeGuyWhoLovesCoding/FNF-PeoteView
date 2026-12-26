@echo off
setlocal
pushd "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if not "%ERRORLEVEL%"=="0" (
  echo Could not initialize the Visual Studio x64 environment.
  exit /b 1
)

rem 1) Header-only FVC8 format tests (interleaved incremental SoA, IDs, sign bit, file).
cl /nologo /std:c++17 /O2 /EHsc /W4 /I"..\include" test_chart_format.cpp /Fe:test_chart_format.exe
if not "%ERRORLEVEL%"=="0" exit /b 1

rem 2) Chart extern note-field/note-tool tests (converted Haxe lines + store).
cl /nologo /std:c++17 /O2 /EHsc /W4 /I".." /I"..\include" test_note_tools.cpp /Fe:test_note_tools.exe
if not "%ERRORLEVEL%"=="0" exit /b 1

rem 2b) The same note-tool tests on the scalar (no-SSE2) range kernels; both
rem     the SSE2 and scalar builds must pass the same checks.
cl /nologo /std:c++17 /O2 /EHsc /W4 /DFVC_EDIT_NO_SSE2 /I".." /I"..\include" test_note_tools.cpp /Fe:test_note_tools_scalar.exe
if not "%ERRORLEVEL%"=="0" exit /b 1

rem 3) Compile the public extern wrapper (chart_file.cpp) so the new externs
rem    declared in chart_file.h are checked against their definitions.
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
