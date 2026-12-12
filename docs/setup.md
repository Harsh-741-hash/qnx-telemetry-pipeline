# Raspberry Pi 5 QNX 8.0 Setup Notes

1. Install QNX Software Center, then **QNX SDP 8.0** and the **Raspberry Pi 5 Quick Start Image** (`com.qnx.qnx800.quickstart.rpi5`).
2. Unpack the quickstart tarball (`rpi5.img`) and flash it to a 16 GB+ microSD card with Raspberry Pi Imager (*Use custom*, skip Pi OS customization).
3. Edit `wpa_supplicant.conf` on the FAT32 boot partition with your Wi-Fi SSID/PSK (LF line endings) and boot the Pi.
4. Log in over SSH (`qnxuser@qnxpi.local`) and change default passwords:
   ```bat
   ssh -m hmac-sha2-256 qnxuser@qnxpi.local
   ```
5. Check target info and `/dev/thermal` format:
   ```sh
   uname -a          # QNX qnxpi 8.0.0 ... RaspberryPi5 aarch64le
   cat /dev/thermal  # e.g. 37.28 (bare Celsius float, no newline)
   pidin info
   ```
6. Note: `SCHED_FIFO` and `mlockall` require `sudo` (or root) on the target.
