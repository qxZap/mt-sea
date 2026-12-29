@echo off
rem Builds the Sea plugin: the whole Boater Town plugin, one DLL.
setlocal
set VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat
if not exist "%VCVARS%" (echo MSVC 2022 not found: %VCVARS% & exit /b 1)
call "%VCVARS%" >nul
cd /d "%~dp0"
if not exist out\obj mkdir out\obj
cl /nologo /O2 /MT /EHsc /std:c++17 /c plugins\sea.cpp /Fo:out\obj\sea.obj || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /c plugins\swim.cpp /Fo:out\obj\swim.obj || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /c plugins\boats.cpp /Fo:out\obj\boats.obj || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /c plugins\owner_share.cpp /Fo:out\obj\owner_share.obj || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /c plugins\boater_town.cpp /Fo:out\obj\boater_town.obj || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /c plugins\water_physics.cpp /Fo:out\obj\water_physics.obj || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /c plugins\rental_grace.cpp /Fo:out\obj\rental_grace.obj || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /DPERFORMANCE_PART /c plugins\performance.cpp /Fo:out\obj\performance.obj || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /DREARCAM_PART /c plugins\rear_cam.cpp /Fo:out\obj\rear_cam.obj || exit /b 1
link /nologo /dll /out:out\mt_plugin_Sea.dll out\obj\sea.obj out\obj\swim.obj out\obj\boats.obj out\obj\owner_share.obj out\obj\boater_town.obj out\obj\water_physics.obj out\obj\rental_grace.obj out\obj\performance.obj out\obj\rear_cam.obj user32.lib || exit /b 1
echo built %~dp0out
