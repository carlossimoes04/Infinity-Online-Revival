@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars32.bat"
if errorlevel 1 (
    echo [ERRO] Nao foi possivel inicializar vcvars32.bat do Visual Studio 2022.
    exit /b 1
)

if not exist "..\build" mkdir "..\build"

cl /nologo /LD /O2 /MT /W4 /EHsc ^
    /Fe:"..\build\bink2w32.dll" ^
    /Fo:"..\build\dllmain.obj" ^
    dllmain.cpp ^
    /link /DEF:bink2w32.def /OUT:"..\build\bink2w32.dll" /IMPLIB:"..\build\bink2w32.lib"

if errorlevel 1 (
    echo [ERRO] Falha na compilacao.
    exit /b 1
)

echo.
echo [OK] Compilado com sucesso em ..\build\bink2w32.dll
endlocal
