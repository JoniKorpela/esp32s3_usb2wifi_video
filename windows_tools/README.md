# Windows video relay tools

The STA joins Wi-Fi `joni`, receives MPEG-TS bytes over native USB OTG TinyUSB CDC,
and sends raw MPEG-TS UDP payloads to `10.113.173.45:5000`. UART0 carries ESP-IDF
logs. The AP firmware is not part of this direct-to-PC path.

## Monitor ESP-IDF logs

Flash through the USB-Serial/JTAG port, for example:

```powershell
idf.py -p COM8 build flash
```

After Wi-Fi connects, Windows enumerates the TinyUSB CDC device. The USB-Serial/JTAG
port is used for flashing; application logs use UART0 (GPIO43 TX, GPIO44 RX),
available through a USB-to-UART adapter at 115200 baud.

## Send a video file to the STA over USB CDC

Connect the ESP32-S3 native USB OTG connector to a USB host port on this Windows PC.
Find the TinyUSB CDC COM port in Device Manager or with
`py -m serial.tools.list_ports -v`, then install pySerial and send an encoded
video file:

```powershell
python -m pip install pyserial
python .\windows_tools\send_video.py .\video.ts --port COM7
```

The input must be MPEG-TS for VLC live playback. Convert an H.264 elementary
stream with FFmpeg if needed:

```powershell
ffmpeg -i .\video.h264 -c:v copy -f mpegts .\video.ts
```

The sender paces the file at 500,000 bytes/second by default. Set `--rate` to
approximately the MPEG-TS bitrate in bytes/second if the video plays too fast or
too slowly (for example, `--rate 750000` for about 6 Mbit/s).

## Receive the UDP stream on this PC

Start the receiver before sending the file:

```powershell
python .\windows_tools\receive_udp.py .\received.ts --port 5000
```

Allow VLC (or Python) to receive traffic on the Windows **Private** network if
Windows Firewall prompts. Stop the Python receiver with Ctrl+C after sending
completes. It saves the raw UDP payloads to the requested file.

For live playback in VLC, use **Media → Open Network Stream** and enter
`udp://@:5000`. Stop the Python UDP receiver first if it is already bound to port
5000.

UDP has no retransmission, so packet loss can make playback glitch or corrupt the
saved file.
