@echo off
setlocal
pushd "%~dp0.."
if not exist .freebuff mkdir .freebuff
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
  echo Could not initialize the Visual Studio x64 environment.
  popd
  exit /b 1
)
cl /nologo /std:c++17 /O2 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /I"src\underlying\data\chart" /Fo:.freebuff\amplify_fvc_spam.obj /Fe:.freebuff\amplify_fvc_spam.exe tools\amplify_fvc_spam.cpp /link psapi.lib
if errorlevel 1 (
  popd
  exit /b 1
)
.freebuff\amplify_fvc_spam.exe %*
set RC=%ERRORLEVEL%
popd
exit /b %RC%
