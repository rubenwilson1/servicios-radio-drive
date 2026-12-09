# Servicios Radio Drive

Monta nubes como unidades de disco de Windows, disponibles desde que arranca el
equipo. En esta primera versión: FTP/FTPS, SFTP y WebDAV (más adelante:
Dropbox, Google Drive y Mega).

- Se ejecuta como servicio de Windows: las unidades se montan solas al
  arrancar, sin abrir ningún programa.
- El panel (accesible con NVDA) solo sirve para conectar, editar y eliminar
  unidades. Cerrarlo no desmonta nada.
- Sin caché en disco: la lectura se hace por bloques en memoria y los archivos
  que se escriben se arman en memoria (con límite configurable) y se suben al
  cerrarlos. Nada ocupa espacio del disco local.
- Las claves se guardan cifradas (DPAPI, ámbito de equipo) en
  `C:\ProgramData\ServiciosRadioDrive\drives.json`, carpeta restringida a
  SYSTEM y Administradores.

## Requisitos

- Windows 10 o 11 de 64 bits.
- El instalador incluye e instala el controlador Dokan 2.3.

## Uso

1. Instala `ServiciosRadioDrive-Setup.exe` (pide permisos de administrador).
2. Al terminar se abre el panel. Pulsa **Añadir** y rellena:
   - Tipo: FTP/FTPS, SFTP o WebDAV.
   - Servidor: para FTP/SFTP el host (por ejemplo `ftp.misitio.es`); para
     WebDAV la URL completa (por ejemplo `https://miwebdav.es/carpeta`).
   - Letra de unidad libre.
3. **Probar conexión** comprueba usuario y clave antes de guardar.
4. Al aceptar, la unidad queda montada y se montará sola en cada arranque.

### Detalles y límites de esta versión

- Los archivos que se escriben se guardan primero en memoria y se suben al
  cerrarlos. El tamaño máximo de escritura es configurable por unidad
  (256 MB por defecto). Leer no tiene límite.
- Las carpetas se vuelven a leer del servidor cada pocos segundos; los cambios
  hechos desde otro equipo aparecen con un pequeño retraso.
- Las unidades se ven en el Explorador de todos los usuarios del equipo.

## Compilar

Requiere Visual Studio 2022, CMake, vcpkg (`curl[ssl,ssh,sspi]` y `wxwidgets`,
triplete `x64-windows-static`) y Dokan 2.3.1 (cabeceras y `dokan2.lib`).

```
cmake -B build -A x64 -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%/scripts/buildsystems/vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows-static -DDOKAN_INCLUDE=<dokan-inc> -DDOKAN_LIB=<dokan2.lib>
cmake --build build --config Release
build\Release\srd_selftest.exe
```

El flujo de GitHub Actions (`.github/workflows/build.yml`) hace todo esto,
prueba el cliente contra servidores FTP y WebDAV de verdad y genera el
instalador.

## Licencia

Copyright (c) 2026 Servicios de Radio. Todos los derechos reservados.
Véase el archivo `LICENSE`.
