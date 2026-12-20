# Direct-IP firmware updates

The ESP32 serves its firmware update page over HTTPS on port 8443. It uses the inactive application slot and leaves calibration data in the existing `settings` NVS namespace. The update page works independently of the playback server.

## First installation over USB

1. Back up the existing calibration. Choose the ESP32's IPv4 address. It can come from a router reservation or an unused static address outside the DHCP pool. Use the same address for the TLS certificate and the update page.
2. From the inner `Player Piano` directory, copy [`include/Passwords.h.example`](Player%20Piano/include/Passwords.h.example) to the ignored `include/Passwords.h`. Set `PIANO_WIFI_SSID`, `PIANO_WIFI_PASSWORD`, and `PIANO_SERVER_HOST` to local values as C++ string macros. `PIANO_SERVER_HOST` is a hostname or IP without a scheme. Set `PIANO_SERVER_PORT` to your server's Socket.IO port. The server repository's Docker Compose setup defaults to 8080. An empty playback host allows OTA while the playback server is unavailable.
3. Generate the local certificate and update token. Enter the piano's IPv4 address and your router's LAN IPv4 address when prompted. Omit `--gateway $gatewayIp` from the command to keep DHCP, or set `--prefix-length` for a static subnet other than /24. If OpenSSL is outside `PATH`, pass `--openssl` with its executable path.

   ```powershell
   $pianoIp = Read-Host 'ESP32 IPv4 address'
   $gatewayIp = Read-Host 'Router LAN IPv4 address'
   python tools/provision_ota.py $pianoIp --gateway $gatewayIp
   pio run -e esp32doit-devkit-v1-websocket-provision -t upload --upload-port COM5
   pio device monitor -e esp32doit-devkit-v1-websocket-provision
   ```

   Replace `COM5` with the ESP32 serial port. Use the regular upload target so the calibration partition stays intact. The monitor reports the connected address and when the HTTPS listener starts.

4. Trust `.pio/ota-provision/ca.pem` on the upload computer so the browser can verify the ESP32's HTTPS certificate. Enter the token from `.pio/ota-provision/token.txt` to authorize each upload. Use both files from the provisioning run that produced the USB image flashed to the ESP32. Keep the provisioning directory, generated header, and USB provisioning build local. The certificate covers the reserved IP and is valid for one year. To replace credentials, archive the ignored provisioning directory and header, generate replacements, and run the USB provisioning build again.

## Upload an application image

1. In the firmware directory, run `pio run -e esp32doit-devkit-v1-websocket`.
2. Stop song playback and any browser calibration run, and release free-play keys.
3. Open `https://<ESP32-IP>:8443/`, select `.pio/build/esp32doit-devkit-v1-websocket/firmware.bin`, enter the update token, and confirm installation.
4. Wait for **Update confirmed**. The page shows the running image fingerprint after reboot. **Previous image retained** means the previous application is running following an interrupted activation or rollback.

The page sends the application image and its SHA-256 over HTTPS. For an authorized scripted upload, send the image as the raw body of `POST /firmware`, with `X-Piano-Token` and the lowercase hex `X-Piano-SHA256` headers. A `202` response reports the expected image fingerprint. Poll `GET /status` after reconnecting and compare the fingerprint and `confirmed` result. The OTA upload target accepts images built with the Player Piano OTA application marker.

## Bench verification

- Decode the installed partition table and confirm both app slots and rollback support. Measure GPIO 25 and the actuator supply through a successful update, reboot, and forced rollback. Start with the actuator supply disconnected.
- Try starting OTA during song playback, held free-play notes, an audition, and an active calibration probe. Confirm rejection and regular playback afterward.
- Try an incorrect token, a wrong image, a modified digest, and a disconnected upload. Verify that the current image still boots and the actuator interlock releases only after the PWM checks pass.
- Interrupt power during an upload. Force a first-boot failure by temporarily withholding the Wi-Fi connection. Verify rollback and calibration retention. Measure TLS heap and task stack headroom on the installed controller.
