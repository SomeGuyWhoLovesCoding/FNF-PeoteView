@echo off
setlocal
pushd "%~dp0.."
set "OUT=%TEMP%\fopv_notepool_test"
if exist "%OUT%" rmdir /s /q "%OUT%"
mkdir "%OUT%\underlying\rhythm" "%OUT%\underlying\data\chart" "%OUT%\tooling" "%OUT%\peote\view"
copy src\underlying\rhythm\NotePool.hx "%OUT%\underlying\rhythm\" >nul
copy src\tooling\Stack.hx "%OUT%\tooling\" >nul
copy src\underlying\data\chart\MetaNote.hx "%OUT%\underlying\data\chart\" >nul
copy src\underlying\data\chart\MetaNoteCmd.hx "%OUT%\underlying\data\chart\" >nul
xcopy /e /i /q /y fvc-tests\haxe_notepool "%OUT%" >nul
pushd "%OUT%"
"C:\HaxeToolKit\haxe\haxe.exe" -cp . -main TestNotePool --interp
set RC=%ERRORLEVEL%
popd
rmdir /s /q "%OUT%"
popd
exit /b %RC%
