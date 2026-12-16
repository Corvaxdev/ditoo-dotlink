# DitooLive · voice GPT on a Ditoo Pro

[Русский](README.md) · [Release](https://github.com/Corvaxdev/ditoo-dotlink/releases/tag/v1.15.1-ditoolive.1.10.0) · [Firmware and installation](firmware/README.md) · [Build](docs/build.md) · [Architecture](docs/architecture.md) · [Diagnostics](docs/guide.md)

Say **«Привет, э-эс-пэ»** or open the first GPT menu item and press the lever on the ready face. Once the headset is ready, GPT-Live greets you. Two short tones are the fallback cue. Adjust call volume with ↑ and ↓. Press the lever to cancel or hang up. Wait for the call screen to close before starting another call.

**A successful wake immediately starts a paid OpenAI Live API session.** A similar sound or recording may trigger it. You need your own API project, a key, compatible model access and 2.4 GHz Wi-Fi. Personal Dot history and ChatGPT subscriptions are separate. After setup the two boards and speaker work without a phone or PC.

## Hardware

- **Ditoo Pro Hardware24** runs a custom GPT menu on the exact 24020 test firmware. The patch changes the menu and game selection. Only Tank and two gallery animations remain. The speaker uses its own audio and volume controls.
- **ESP32-WROOM-32** maintains Bluetooth Classic control and hands-free signalling. The voice channel opens for calls. Connect its GPIO17 TX to S3 GPIO6 RX, GPIO16 RX to S3 GPIO11 TX, and GND to GND. Both boards use separate power and 3.3 V UART.
- **Waveshare ESP32-S3-LCD-1.47B** handles local Russian WakeNet 10 detection, Wi-Fi, Opus, WebRTC and session control. No OpenAI connection is prepared before activation. GPT-Live 1.1 can delegate complex questions and web searches to GPT-6.2 Sol.

## Limits and verification

The voice session uses Russian instructions. Try «Заверши разговор» to request a hangup. The model may say goodbye without calling `end_call`. The S3 also checks transcript events for an explicit sign-off or matching farewells. If the screen stays open, use the lever. Zero volume does not mute the microphone. Check `HISTORY` on S3 for the latest `confirmed=1` close receipt.

The development pair was tested in live calls. The public distributions use local pairing and contain no provisioned network, key or factory Divoom image. Use the complete [installation guide](firmware/README.md) before flashing. The guide and diagnostic notes are in Russian. Do not write a `.d2patch` directly to the speaker.

[Original code and documentation under MIT](LICENSE) · [Third-party terms](THIRD_PARTY.md) · [Previous single-board release](https://github.com/Corvaxdev/ditoo-dotlink/tree/v1.9.4-dotlink.43)
