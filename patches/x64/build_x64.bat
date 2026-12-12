@echo off
rem WoWTranslateDirect x64 build script (MSVC x64, static CRT, MASM detour)
set CLROOT=E:\ìÅ²ÊIDE\data\VC\VC2022\14.41.34120
set SDK=E:\ìÅ²ÊIDE\data\VC\Windows Kits\10
set SDKVER=10.0.19041.0

set INCLUDE=%CLROOT%\include;%SDK%\Include\%SDKVER%\um;%SDK%\Include\%SDKVER%\shared;%SDK%\Include\%SDKVER%\ucrt
set LIB=%CLROOT%\lib\x64;%SDK%\Lib\%SDKVER%\um\x64;%SDK%\Lib\%SDKVER%\ucrt\x64

cd /d %~dp0

if not exist build mkdir build
del /q build\*.dll build\*.obj build\*.lib build\*.exp build\*.map 2>nul

echo === assemble detour stub (MASM x64) ===
"%CLROOT%\bin\Hostx64\x64\ml64.exe" /nologo /c /Fo build\detour_x64.obj src\detour_x64.asm
if errorlevel 1 goto fail
if not exist build\detour_x64.obj goto fail

echo === build dinput8.dll (x64 proxy) ===
"%CLROOT%\bin\Hostx64\x64\cl.exe" /nologo /utf-8 /O2 /MT /EHsc /LD /W3 ^
  /Fe:build\dinput8.dll src\dinput8_proxy.cpp ^
  /link /DEF:src\dinput8.def
if errorlevel 1 goto fail

echo === build WoWTranslateDirect.dll (x64 engine) ===
"%CLROOT%\bin\Hostx64\x64\cl.exe" /nologo /utf-8 /O2 /MT /EHsc /LD /W3 /std:c++17 ^
  /I third_party ^
  /Fe:build\WoWTranslateDirect.dll src\direct_main.cpp src\translator.cpp src\wt_log.cpp build\detour_x64.obj ^
  /link winhttp.lib /MAP:build\WoWTranslateDirect.map /MAPINFO:EXPORTS
if errorlevel 1 goto fail
if not exist build\WoWTranslateDirect.dll goto fail

if not exist ..\..\assets\direct-dll-x64 mkdir ..\..\assets\direct-dll-x64
copy /y build\dinput8.dll ..\..\assets\direct-dll-x64\dinput8.dll >nul
copy /y build\WoWTranslateDirect.dll ..\..\assets\direct-dll-x64\WoWTranslateDirect.dll >nul
echo BUILD OK
exit /b 0

:fail
echo BUILD FAILED
exit /b 1
