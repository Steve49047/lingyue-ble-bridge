# LINGYUE BLE Bridge

ESP32-S3 BLE scanner / client for a LINGYUE-BLE device.

## Features

- Active BLE scan
- Auto-connect to `LINGYUE-BLE`
- Manual scan, list, connect and disconnect over USB serial
- GATT service/characteristic discovery
- Subscribe to notify/indicate characteristics
- Read/write/hex commands
- Logs all notifications to serial
- Works with the server's web serial console (`serial-dash`)

## Serial

115200 8N1.

```text
help
scan
list
auto 0|1
connect <index|mac>
disconnect
services
read <uuid>
write <uuid> <hex>
sub <uuid> 0|1
notify 0|1
readall
status
```

## Build

GitHub Actions builds the sketch and uploads `lingyue-merged.bin`.

Flash at `0x0`:

```bash
esptool --chip esp32s3 write_flash 0x0 lingyue-merged.bin
```

## Use

Use only on devices you own or are authorized to test.
