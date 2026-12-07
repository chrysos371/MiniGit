@echo off
setlocal
chcp 65001 >nul
echo [MiniGit] Compiling C++ core engine...

where g++ >nul 2>nul
if %errorlevel%==0 goto :use_gpp

where cl >nul 2>nul
if %errorlevel%==0 goto :use_cl

if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" (
    for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath`) do (
        if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" (
            call "%%i\VC\Auxiliary\Build\vcvars64.bat" >nul
            goto :use_cl
        )
    )
)

echo [ERR] Neither g++ nor cl.exe found. Please run from MinGW or VS Developer Command Prompt.
exit /b 1

:use_gpp
g++ -O2 -Wall -Wextra -std=c++11 core\common.cpp core\hash_table.cpp core\merkle_tree.cpp core\repo_store.cpp core\commit_dag.cpp core\diff_merge.cpp core\main.cpp -o minigit.exe
if not %errorlevel%==0 exit /b 1
echo [OK] Built minigit.exe using g++.
exit /b 0

:use_cl
cl /nologo /utf-8 /EHsc /O2 /W3 /D_CRT_SECURE_NO_WARNINGS /Fe:minigit.exe core\common.cpp core\hash_table.cpp core\merkle_tree.cpp core\repo_store.cpp core\commit_dag.cpp core\diff_merge.cpp core\main.cpp
if not %errorlevel%==0 exit /b 1
del *.obj 2>nul
echo [OK] Built minigit.exe using MSVC cl.
exit /b 0
