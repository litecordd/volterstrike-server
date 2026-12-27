@echo off
title Volter Strike - server 24/7
cd /d "%~dp0"
rem Keep this PC awake while it is on mains power (the server must never sleep)
powercfg /change standby-timeout-ac 0 >nul 2>&1
powercfg /change hibernate-timeout-ac 0 >nul 2>&1
echo.
echo  VOLTER STRIKE - SERVER FOR EVERYBODY (24/7)
echo  Do not close this window. The server restarts by itself if it ever stops.
echo.
:loop
VolterStrikeServer.exe --public --port 8080
echo  The server stopped - starting again in 3 seconds...
timeout /t 3 /nobreak >nul
goto loop
