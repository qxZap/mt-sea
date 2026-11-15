@echo off
rem Builds the Sea plugin (swimming and boats in one DLL).
setlocal
set VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat
if not exist "%VCVARS%" (echo MSVC 2022 not found: %VCVARS% & exit /b 1)
call "%VCVARS%" >nul
cd /d "%~dp0"
if not exist out\obj mkdir out\obj
cl /nologo /O2 /MT /EHsc /std:c++17 /c plugins\sea.cpp /Fo:out\obj\sea.obj || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /c plugins\swim.cpp /Fo:out\obj\swim.obj || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /c plugins\boats.cpp /Fo:out\obj\boats.obj || exit /b 1
link /nologo /dll /out:out\mt_plugin_Sea.dll out\obj\sea.obj out\obj\swim.obj out\obj\boats.obj user32.lib || exit /b 1
echo built %~dp0out
