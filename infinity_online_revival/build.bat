@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 (
    echo [ERRO] Nao foi possivel inicializar vcvars64.bat do Visual Studio 2022.
    exit /b 1
)
cd /d "%~dp0"
cargo build --release --offline
exit /b %errorlevel%
