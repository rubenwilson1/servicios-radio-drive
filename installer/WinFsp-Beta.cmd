@echo off
setlocal
set "RCLONE=%ProgramFiles%\rclone\rclone.exe"
if not exist "%RCLONE%" (
 echo No se encontro rclone.exe en Program Files\rclone.
 pause
 exit /b 1
)
echo Servidor local de ensayo. Deja esta ventana abierta mientras pruebas.
echo Solo contiene un archivo ficticio y escucha en 127.0.0.1.
echo Pulsa Control+C para cerrar la prueba cuando termines.
"%RCLONE%" serve webdav "%~dp0datos-ficticios" --config NUL --addr 127.0.0.1:39167 --vfs-cache-mode off --read-only
if errorlevel 1 pause
