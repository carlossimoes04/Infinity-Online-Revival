@echo off
setlocal
set "EXE=%~dp0target\debug\base_bridge.exe"
if not exist "%EXE%" (
    call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
    pushd "%~dp0"
    cargo build --bin base_bridge
    popd
)
"%EXE%" %*
endlocal
