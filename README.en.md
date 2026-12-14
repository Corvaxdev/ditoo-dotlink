# DotLink · Ditoo Pro + ESP32

[Русский](README.md) · [Architecture in Russian](docs/architecture.md) · [Controls and tests in Russian](docs/guide.md)

**A voice call to a personal Dot from a Ditoo Pro speaker.** A custom DOT entry sits alongside the speaker’s built-in menu items. The lever starts and ends a call. The up and down keys adjust playback volume.

Once configured, the speaker and a powered ESP32-WROOM-32 use a 2.4 GHz Wi-Fi connection. No computer or phone is in the audio path. Voice processing takes place in the cloud.

```mermaid
flowchart LR
    A["Ditoo Pro<br/>Controls and audio"] <-->|"Bluetooth"| B["ESP32-WROOM-32<br/>DotLink"]
    B <-->|"Wi-Fi · WebRTC"| C["Personal Dot<br/>Cloud service"]
```

## How it works

The speaker runs the display, controls, microphone, echo processing and amplifier. The ESP32 manages the network connection, the saved session and the conversion between Bluetooth headset audio and WebRTC.

An ordinary ESP32 has limited memory. During menu navigation, the devices exchange small status messages over Bluetooth Low Energy. When a call starts, the board releases BLE resources and uses Bluetooth Classic for full-duplex headset audio. The speaker signals hangup over that same audio link.

## Using a configured pair

1. Select Bluetooth on the Ditoo. Open **M → DOT** and press the lever.
2. Wait for the green dot and blue network icon on the face screen.
3. Press the lever again. Start speaking after two tones.
4. Use **↑** and **↓** to change playback volume. Press the lever to end the call.

> **Zero volume leaves the microphone active.** End the call with the lever and wait for the face screen to return.

## What has been tested

A live two-way call ended successfully from the speaker on Ditoo Pro Hardware24 with menu **1.9.1** and **DotLink 38**. The call lasted about 36 seconds. A separate simulation exercised two hours of call time. Long live sessions remain unverified.

DotLink 38 has no fixed call duration. Silent audio packets keep the call active. If no incoming audio packets arrive for 120 seconds, the board ends the call. Network loss or a remote disconnect can end it earlier.

This independent experiment relies on an unofficial service interface that may change. It is not affiliated with Divoom or OpenAI. This repository contains documentation only.
