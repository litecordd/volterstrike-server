@echo off
rem Starts SERVER_24_7.bat every time Windows starts (minimised)
set "S=%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\VolterStrikeServer.bat"
> "%S%" echo @echo off
>> "%S%" echo start "Volter Strike server" /min "%~dp0SERVER_24_7.bat"
echo.
echo  Done: the Volter Strike server will start by itself every time this PC starts.
echo  To remove it, delete this file:
echo  %S%
echo.
pause
