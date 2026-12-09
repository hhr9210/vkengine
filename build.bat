@echo off
setlocal
set "ROOT=%~dp0"

rem Locate Visual Studio Build Tools via vswhere
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSPATH="
if not exist "%VSWHERE%" goto :no_vs
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH goto :no_vs

call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 goto :no_vs

set "CMAKE=%VSPATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "NINJA=%VSPATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
if not exist "%CMAKE%" set "CMAKE=cmake"

rem 着色器编译已纳入 CMake（增量、按时间戳），此处只负责配置与构建

if exist "%NINJA%" (
    "%CMAKE%" -S "%ROOT%." -B "%ROOT%build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MAKE_PROGRAM="%NINJA%"
) else (
    "%CMAKE%" -S "%ROOT%." -B "%ROOT%build"
)
if errorlevel 1 exit /b 1

"%CMAKE%" --build "%ROOT%build" --config Release
if errorlevel 1 exit /b 1

rem 同步资源（即使 ninja 没有重新链接，也确保着色器产物是最新的）
if exist "%ROOT%assets" (
    xcopy "%ROOT%assets" "%ROOT%build\bin\assets" /E /I /Y >nul
)

echo [build] done: %ROOT%build\bin\vkengine.exe
exit /b 0

:no_vs
echo [build] Visual Studio Build Tools not found.
echo [build] Install "Desktop development with C++" or set up CMake/clang manually.
exit /b 1
